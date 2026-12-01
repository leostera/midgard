//! `midgard deploy` (RFD0010): sends an artifact to the hosted platform
//! through its shipment API, byte for byte what `mix midgard.deploy` sends,
//! until the platform runs the binary and its control API (RFD0006 stage 3).
//!
//! The platform verifies and admits what arrives; this side only refuses
//! what the platform would refuse anyway, before uploading it.

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

use bytes::Bytes;
use http::{Method, Request, StatusCode, header};
use http_body_util::{BodyExt, Full};
use serde::Deserialize;

use crate::artifact::{self, ArtifactError};
use crate::manifest::{Entrypoint, MAX_MANIFEST_BYTES};
use crate::platform::{self, Endpoint, HttpsClient, PUBLIC_HOST, error_chain};

pub const CONTENT_TYPE: &str = "application/vnd.midgard.shipment.v1";

const MAGIC: &[u8] = b"MIDGARD-SHIPMENT-1\n";
// The platform's bounds (`Packer.ShipmentUpload`).
const MAX_MODULES: usize = 512;
const MAX_MODULE: usize = 2_000_000;
const MAX_TOTAL: usize = 32_000_000;
const MAX_APPLICATION: usize = 40;

const READY_ATTEMPTS: u32 = 8;
const READY_RETRY: Duration = Duration::from_secs(3);
const READY_TIMEOUT: Duration = Duration::from_secs(25);
const UPLOAD_TIMEOUT: Duration = Duration::from_secs(120);

#[derive(Debug, thiserror::Error)]
pub enum DeployError {
    #[error(transparent)]
    Artifact(#[from] ArtifactError),
    #[error("{path}: {source}")]
    Io { path: PathBuf, source: std::io::Error },
    #[error("the platform won't take this artifact: {0}")]
    Refused(String),
    #[error("{0}")]
    Client(String),
    #[error("deploying to {0} needs a token: set MIDGARD_DEPLOY_TOKEN")]
    TokenRequired(Endpoint),
    #[error("{endpoint} isn't ready ({reason}); nothing was uploaded")]
    NotReady { endpoint: Endpoint, reason: String },
    #[error("can't reach {endpoint}: {reason}")]
    Unreachable { endpoint: Endpoint, reason: String },
    #[error("{endpoint} answered HTTP {status}: {body}")]
    Rejected { endpoint: Endpoint, status: u16, body: String },
    #[error("{endpoint} answered with a deployment that doesn't match the upload: {body}")]
    UnexpectedAnswer { endpoint: Endpoint, body: String },
}

/// An artifact as the platform receives it: the manifest's exact bytes and
/// each module's, in manifest order.
#[derive(Debug, Clone)]
pub struct Shipment {
    pub application: String,
    pub entrypoint: Entrypoint,
    manifest: Vec<u8>,
    modules: Vec<(String, Arc<[u8]>)>,
}

impl Shipment {
    /// Reads an artifact directory through the runtime's own reader, which
    /// checks its layout, sizes and checksums, then the platform's bounds.
    pub fn read(path: &Path) -> Result<Shipment, DeployError> {
        let artifact = artifact::read(path)?;
        let manifest_path = path.join("manifest.json");
        let manifest = fs::read(&manifest_path).map_err(|source| DeployError::Io { path: manifest_path, source })?;
        let modules: Vec<(String, Arc<[u8]>)> = artifact
            .manifest
            .modules
            .iter()
            .zip(artifact.modules)
            .map(|(record, bytes)| (record.name.as_str().to_owned(), bytes))
            .collect();
        let shipment = Shipment {
            application: artifact.manifest.application,
            entrypoint: artifact.manifest.entrypoint,
            manifest,
            modules,
        };
        shipment.check()?;
        Ok(shipment)
    }

    fn check(&self) -> Result<(), DeployError> {
        let refuse = |message: String| Err(DeployError::Refused(message));
        if !valid_application(&self.application) {
            return refuse(format!(
                "its application name {:?} must be 1 to {MAX_APPLICATION} lowercase letters, digits or underscores, starting with a letter",
                self.application
            ));
        }
        if self.manifest.len() > MAX_MANIFEST_BYTES {
            return refuse(format!("its manifest is over {MAX_MANIFEST_BYTES} bytes"));
        }
        if !(1..=MAX_MODULES).contains(&self.modules.len()) {
            return refuse(format!("it has {} modules, and at most {MAX_MODULES} fit", self.modules.len()));
        }
        if let Some((name, bytes)) = self.modules.iter().find(|(_, bytes)| bytes.len() > MAX_MODULE) {
            return refuse(format!("{name} is {} bytes, and modules are at most {MAX_MODULE}", bytes.len()));
        }
        let total = self.total_bytes();
        if total > MAX_TOTAL {
            return refuse(format!("its modules weigh {total} bytes, and at most {MAX_TOTAL} fit"));
        }
        Ok(())
    }

    pub fn module_count(&self) -> usize {
        self.modules.len()
    }

    pub fn total_bytes(&self) -> usize {
        self.modules.iter().map(|(_, bytes)| bytes.len()).sum()
    }

    /// The wire format: a magic line, the manifest's length (u32) and the
    /// module count (u16), the manifest, then each module's name length
    /// (u16), byte length (u32), name and bytes. All integers big-endian.
    pub fn encode(&self) -> Vec<u8> {
        let mut wire = Vec::with_capacity(MAGIC.len() + 6 + self.manifest.len() + self.total_bytes());
        wire.extend_from_slice(MAGIC);
        wire.extend_from_slice(&(self.manifest.len() as u32).to_be_bytes());
        wire.extend_from_slice(&(self.modules.len() as u16).to_be_bytes());
        wire.extend_from_slice(&self.manifest);
        for (name, bytes) in &self.modules {
            wire.extend_from_slice(&(name.len() as u16).to_be_bytes());
            wire.extend_from_slice(&(bytes.len() as u32).to_be_bytes());
            wire.extend_from_slice(name.as_bytes());
            wire.extend_from_slice(bytes);
        }
        wire
    }
}

fn valid_application(name: &str) -> bool {
    let mut chars = name.chars();
    name.len() <= MAX_APPLICATION
        && chars.next().is_some_and(|c| c.is_ascii_lowercase())
        && chars.all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '_')
}

/// What the platform deployed.
#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct Deployed {
    pub slug: String,
    pub digest: String,
    pub modules: usize,
    /// The worker's public URL, or its path on a local platform.
    pub path: String,
}

impl Deployed {
    /// The URL to call the worker at.
    pub fn url(&self, endpoint: &Endpoint) -> String {
        if self.path.starts_with("https://") { self.path.clone() } else { format!("{endpoint}{}", self.path) }
    }

    /// The checks `mix midgard.deploy` makes: the slug is the application's
    /// name, or its first 23 characters and 16 hex digits, and the path is
    /// the one that slug gets.
    fn matches(&self, application: &str) -> bool {
        let prefix: String = application.chars().take(23).collect();
        let suffixed = self.slug.strip_prefix(&format!("{prefix}_")).is_some()
            && self.slug.rsplit_once('_').is_some_and(|(_, suffix)| suffix.len() == 16 && is_lower_hex(suffix))
            && valid_slug_characters(&self.slug);
        let public = format!("https://{}.{PUBLIC_HOST}/", self.slug.replace('_', "-"));
        (self.slug == application || suffixed)
            && (self.path == format!("/run/{}/", self.slug) || self.path == public)
            && self.digest.len() == 64
            && is_lower_hex(&self.digest)
            && (1..=MAX_MODULES).contains(&self.modules)
    }
}

fn is_lower_hex(text: &str) -> bool {
    text.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn valid_slug_characters(slug: &str) -> bool {
    slug.starts_with(|c: char| c.is_ascii_lowercase())
        && slug.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
}

/// What happened, as the deploy goes; the caller decides how to show it.
pub enum Progress {
    /// The platform isn't ready, as when it restarts; the upload waits.
    Waiting { attempt: u32, attempts: u32, reason: String },
}

/// Uploads a shipment and returns what the platform deployed. On the public
/// platform, it first waits for the runtime to be ready, as an upload that
/// arrives while it restarts is lost.
pub async fn upload(
    endpoint: &Endpoint,
    token: Option<&str>,
    shipment: &Shipment,
    mut progress: impl FnMut(Progress),
) -> Result<Deployed, DeployError> {
    if token.is_none() && endpoint.needs_token() {
        return Err(DeployError::TokenRequired(endpoint.clone()));
    }
    let client = platform::client().map_err(DeployError::Client)?;
    if endpoint.is_public() {
        wait_until_ready(&client, endpoint, &mut progress).await?;
    }

    let mut request = Request::builder()
        .method(Method::POST)
        .uri(endpoint.url(&format!("/api/deployments/{}", shipment.application)))
        .header(header::CONTENT_TYPE, CONTENT_TYPE);
    if let Some(token) = token {
        request = request.header(header::AUTHORIZATION, format!("Bearer {token}"));
    }
    let request = request.body(Full::new(Bytes::from(shipment.encode()))).expect("a well-formed request");
    let unreachable = |reason: String| DeployError::Unreachable { endpoint: endpoint.clone(), reason };
    let response = tokio::time::timeout(UPLOAD_TIMEOUT, client.request(request))
        .await
        .map_err(|_| unreachable(format!("no answer within {} s", UPLOAD_TIMEOUT.as_secs())))?
        .map_err(|error| unreachable(error_chain(&error)))?;
    let status = response.status();
    let body = response.into_body().collect().await.map_err(|error| unreachable(error.to_string()))?.to_bytes();
    let text = || String::from_utf8_lossy(&body).chars().take(512).collect::<String>();
    if status != StatusCode::CREATED {
        return Err(DeployError::Rejected { endpoint: endpoint.clone(), status: status.as_u16(), body: text() });
    }
    match serde_json::from_slice::<Deployed>(&body) {
        Ok(deployed) if deployed.matches(&shipment.application) => Ok(deployed),
        _ => Err(DeployError::UnexpectedAnswer { endpoint: endpoint.clone(), body: text() }),
    }
}

async fn wait_until_ready(
    client: &HttpsClient,
    endpoint: &Endpoint,
    progress: &mut impl FnMut(Progress),
) -> Result<(), DeployError> {
    let not_ready = |reason: String| DeployError::NotReady { endpoint: endpoint.clone(), reason };
    for attempt in 1..=READY_ATTEMPTS {
        let request = Request::builder()
            .uri(endpoint.url("/api/deployments/ready"))
            .body(Full::new(Bytes::new()))
            .expect("a well-formed request");
        let retry = match tokio::time::timeout(READY_TIMEOUT, client.request(request)).await {
            Ok(Ok(response)) if response.status() == StatusCode::NO_CONTENT => return Ok(()),
            Ok(Ok(response)) if matches!(response.status().as_u16(), 502 | 503) => {
                format!("HTTP {}", response.status().as_u16())
            }
            Ok(Ok(response)) => return Err(not_ready(format!("HTTP {}", response.status().as_u16()))),
            Ok(Err(error)) => error_chain(&error),
            Err(_) => format!("no answer within {} s", READY_TIMEOUT.as_secs()),
        };
        if attempt == READY_ATTEMPTS {
            return Err(not_ready(retry));
        }
        progress(Progress::Waiting { attempt, attempts: READY_ATTEMPTS, reason: retry });
        tokio::time::sleep(READY_RETRY).await;
    }
    unreachable!("the last attempt returns")
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::manifest::Protocol;
    use crate::manifest::tests::manifest_json;

    fn artifact(root: &Path, modules: &[(&str, &[u8])]) -> PathBuf {
        let path = root.join("demo.midgard");
        fs::create_dir_all(path.join("modules")).unwrap();
        fs::write(path.join("manifest.json"), manifest_json(modules).to_string()).unwrap();
        for (name, bytes) in modules {
            fs::write(path.join("modules").join(format!("{name}.beam")), bytes).unwrap();
        }
        path
    }

    /// The platform's parser (`Packer.ShipmentUpload.parse/1`), in Rust.
    fn parse(wire: &[u8]) -> (Vec<u8>, Vec<(String, Vec<u8>)>) {
        let rest = wire.strip_prefix(MAGIC).expect("magic");
        let size = u32::from_be_bytes(rest[..4].try_into().unwrap()) as usize;
        let count = u16::from_be_bytes(rest[4..6].try_into().unwrap()) as usize;
        let manifest = rest[6..6 + size].to_vec();
        let mut rest = &rest[6 + size..];
        let mut modules = Vec::new();
        for _ in 0..count {
            let name_size = u16::from_be_bytes(rest[..2].try_into().unwrap()) as usize;
            let beam_size = u32::from_be_bytes(rest[2..6].try_into().unwrap()) as usize;
            let name = String::from_utf8(rest[6..6 + name_size].to_vec()).unwrap();
            modules.push((name, rest[6 + name_size..6 + name_size + beam_size].to_vec()));
            rest = &rest[6 + name_size + beam_size..];
        }
        assert!(rest.is_empty(), "trailing bytes");
        (manifest, modules)
    }

    #[test]
    fn encodes_the_manifest_and_modules_as_the_platform_parses_them() {
        let root = tempfile::tempdir().unwrap();
        let path = artifact(root.path(), &[("demo", b"FOR1 demo"), ("demo_util", b"FOR1 util")]);
        let shipment = Shipment::read(&path).unwrap();
        let (manifest, modules) = parse(&shipment.encode());
        assert_eq!(manifest, fs::read(path.join("manifest.json")).unwrap(), "the manifest's exact bytes");
        assert_eq!(
            modules,
            vec![("demo".to_owned(), b"FOR1 demo".to_vec()), ("demo_util".to_owned(), b"FOR1 util".to_vec())]
        );
        assert_eq!((shipment.application.as_str(), shipment.module_count(), shipment.total_bytes()), ("demo", 2, 18));
    }

    #[test]
    fn refuses_what_the_platform_would() {
        let shipment = |application: &str, modules: usize, size: usize| Shipment {
            application: application.into(),
            entrypoint: Entrypoint {
                module: "demo".parse().unwrap(),
                function: "handle".parse().unwrap(),
                protocol: Protocol::MidgardBytesV1,
            },
            manifest: b"{}".to_vec(),
            modules: (0..modules).map(|i| (format!("m{i}"), Arc::from(vec![0u8; size]))).collect(),
        };
        assert!(shipment("demo", 512, 1).check().is_ok());
        let refused = |s: Shipment| s.check().unwrap_err().to_string();
        assert!(refused(shipment("demo", 513, 1)).contains("513 modules, and at most 512 fit"));
        assert!(refused(shipment("demo", 1, MAX_MODULE + 1)).contains("m0 is 2000001 bytes"));
        assert!(refused(shipment("demo", 20, 1_900_000)).contains("at most 32000000 fit"));
        assert!(refused(shipment("Demo", 1, 1)).contains("application name \"Demo\""));
        assert!(refused(shipment(&"a".repeat(41), 1, 1)).contains("application name"));
    }

    #[test]
    fn accepts_only_the_deployment_it_asked_for() {
        let deployed = |slug: &str, path: &str| Deployed {
            slug: slug.into(),
            digest: "a".repeat(64),
            modules: 2,
            path: path.into(),
        };
        assert!(deployed("demo", "/run/demo/").matches("demo"));
        let slug = "hello_worker_0123456789abcdef";
        assert!(deployed(slug, "https://hello-worker-0123456789abcdef.midgard.leostera.dev/").matches("hello_worker"));
        assert!(!deployed(slug, "https://elsewhere.example.com/").matches("hello_worker"));
        assert!(!deployed("other_0123456789abcdef", "/run/other_0123456789abcdef/").matches("hello_worker"));
        assert!(!deployed("hello_worker_0123", "/run/hello_worker_0123/").matches("hello_worker"));
        assert!(!Deployed { digest: "xyz".into(), ..deployed("demo", "/run/demo/") }.matches("demo"));
    }

    #[tokio::test]
    async fn needs_a_token_for_a_remote_platform() {
        let root = tempfile::tempdir().unwrap();
        let shipment = Shipment::read(&artifact(root.path(), &[("demo", b"FOR1 demo")])).unwrap();
        let endpoint: Endpoint = "https://midgard.example.com".parse().unwrap();
        let error = upload(&endpoint, None, &shipment, |_| {}).await.unwrap_err().to_string();
        assert_eq!(error, "deploying to https://midgard.example.com needs a token: set MIDGARD_DEPLOY_TOKEN");
    }
}
