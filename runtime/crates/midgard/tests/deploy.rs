//! `midgard deploy` end to end: the binary packs and checks a `--lib`
//! project, then uploads it to a stand-in platform on 127.0.0.1 that parses
//! the shipment as the platform does (`Packer.ShipmentUpload.parse/1`).

mod common;

use std::convert::Infallible;
use std::path::Path;
use std::process::{Command, Output};
use std::sync::{Arc, Mutex};

use bytes::Bytes;
use http_body_util::{BodyExt, Full};
use hyper::body::Incoming;
use hyper::service::service_fn;
use hyper::{Request, Response, StatusCode};
use hyper_util::rt::TokioIo;

const MAGIC: &[u8] = b"MIDGARD-SHIPMENT-1\n";

/// What the stand-in platform received.
#[derive(Debug, Clone)]
struct Upload {
    path: String,
    content_type: Option<String>,
    authorization: Option<String>,
    manifest: Vec<u8>,
    modules: Vec<(String, Vec<u8>)>,
}

/// Parses a shipment, panicking on anything the platform would refuse.
fn parse(wire: &[u8]) -> (Vec<u8>, Vec<(String, Vec<u8>)>) {
    let rest = wire.strip_prefix(MAGIC).expect("the shipment's magic line");
    let size = u32::from_be_bytes(rest[..4].try_into().unwrap()) as usize;
    let count = u16::from_be_bytes(rest[4..6].try_into().unwrap()) as usize;
    let manifest = rest[6..6 + size].to_vec();
    let mut rest = &rest[6 + size..];
    let mut modules = Vec::with_capacity(count);
    for _ in 0..count {
        let name_size = u16::from_be_bytes(rest[..2].try_into().unwrap()) as usize;
        let beam_size = u32::from_be_bytes(rest[2..6].try_into().unwrap()) as usize;
        let name = String::from_utf8(rest[6..6 + name_size].to_vec()).unwrap();
        modules.push((name, rest[6 + name_size..6 + name_size + beam_size].to_vec()));
        rest = &rest[6 + name_size + beam_size..];
    }
    assert!(rest.is_empty(), "no bytes after the last module");
    (manifest, modules)
}

struct Platform {
    endpoint: String,
    uploads: Arc<Mutex<Vec<Upload>>>,
}

impl Platform {
    /// Answers each upload with `refusal`, or as the platform does when it
    /// deploys one: 201 and the worker's slug and path.
    async fn start(refusal: Option<(u16, &'static str)>) -> Platform {
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let endpoint = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
        let uploads = Arc::new(Mutex::new(Vec::new()));
        let record = Arc::clone(&uploads);
        tokio::spawn(async move {
            loop {
                let (stream, _) = listener.accept().await.unwrap();
                let record = Arc::clone(&record);
                let service = service_fn(move |request: Request<Incoming>| {
                    let record = Arc::clone(&record);
                    async move { Ok::<_, Infallible>(answer(request, refusal, &record).await) }
                });
                tokio::spawn(
                    hyper::server::conn::http1::Builder::new().serve_connection(TokioIo::new(stream), service),
                );
            }
        });
        Platform { endpoint, uploads }
    }

    fn uploads(&self) -> Vec<Upload> {
        self.uploads.lock().unwrap().clone()
    }
}

async fn answer(
    request: Request<Incoming>,
    refusal: Option<(u16, &'static str)>,
    record: &Mutex<Vec<Upload>>,
) -> Response<Full<Bytes>> {
    let header = |name: &str| request.headers().get(name).map(|value| value.to_str().unwrap().to_owned());
    let (content_type, authorization) = (header("content-type"), header("authorization"));
    let path = request.uri().path().to_owned();
    let wire = request.into_body().collect().await.unwrap().to_bytes();
    let (manifest, modules) = parse(&wire);
    let (count, application) = (modules.len(), path.trim_start_matches("/api/deployments/").to_owned());
    record.lock().unwrap().push(Upload { path, content_type, authorization, manifest, modules });
    let (status, body) = match refusal {
        Some((status, body)) => (status, body.to_owned()),
        None => (
            201,
            serde_json::json!({
                "slug": application,
                "digest": "0".repeat(64),
                "modules": count,
                "path": format!("/run/{application}/"),
            })
            .to_string(),
        ),
    };
    let mut response = Response::new(Full::new(Bytes::from(body)));
    *response.status_mut() = StatusCode::from_u16(status).unwrap();
    response
}

/// Runs `midgard deploy` on a `--lib` project, away from the caller's own
/// sign-in and settings.
async fn deploy(root: &Path, app: &str, endpoint: &str, token: Option<&str>) -> Output {
    let config = root.join("config");
    let mut command = Command::new(env!("CARGO_BIN_EXE_midgard"));
    command
        .args(["deploy", "--lib", "lib", "--app", app, "--threads", "2", "--endpoint", endpoint])
        .arg(root)
        .env_remove("MIDGARD_DEPLOY_TOKEN")
        .env_remove("MIDGARD_ENDPOINT")
        .env("HOME", &config)
        .env("XDG_CONFIG_HOME", &config)
        .env("APPDATA", &config);
    if let Some(token) = token {
        command.env("MIDGARD_DEPLOY_TOKEN", token);
    }
    tokio::task::spawn_blocking(move || command.output().unwrap()).await.unwrap()
}

fn said(output: &Output) -> String {
    format!("{}{}", String::from_utf8_lossy(&output.stdout), String::from_utf8_lossy(&output.stderr))
}

#[tokio::test(flavor = "multi_thread")]
async fn uploads_the_artifact_it_packed_and_checked() {
    let root = common::demo_project("deploy");
    let platform = Platform::start(None).await;

    let output = deploy(&root, "demo", &platform.endpoint, Some("secret")).await;
    assert!(output.status.success(), "{}", said(&output));
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("checked: loaded in"), "{stdout}");
    assert!(stdout.contains(&format!("deployed demo to {}/run/demo/", platform.endpoint)), "{stdout}");

    let uploads = platform.uploads();
    let [upload] = uploads.as_slice() else { panic!("one upload, not {}", uploads.len()) };
    assert_eq!(upload.path, "/api/deployments/demo");
    assert_eq!(upload.content_type.as_deref(), Some("application/vnd.midgard.shipment.v1"));
    assert_eq!(upload.authorization.as_deref(), Some("Bearer secret"));
    let artifact = root.join("demo.midgard");
    assert_eq!(upload.manifest, std::fs::read(artifact.join("manifest.json")).unwrap(), "the manifest's own bytes");
    let names: Vec<&str> = upload.modules.iter().map(|(name, _)| name.as_str()).collect();
    assert_eq!(names, ["demo", "demo_util", "dep", "lists"], "the packed modules, in manifest order");
    for (name, bytes) in &upload.modules {
        assert_eq!(bytes, &std::fs::read(artifact.join("modules").join(format!("{name}.beam"))).unwrap(), "{name}");
    }
}

#[tokio::test(flavor = "multi_thread")]
async fn uploads_nothing_that_fails_its_check() {
    let root = common::scratch("deploy");
    common::application(&root.join("lib"), "crashy", "0.1.0", &["crashy"], &["crashy"], &[]);
    let platform = Platform::start(None).await;

    let output = deploy(&root, "crashy", &platform.endpoint, None).await;
    assert!(!output.status.success());
    assert!(said(&output).contains("doesn't run on libbeam, so it was removed and not deployed"), "{}", said(&output));
    assert!(platform.uploads().is_empty());
    assert!(!root.join("crashy.midgard").exists());
}

#[tokio::test(flavor = "multi_thread")]
async fn says_what_the_platform_refused() {
    let root = common::demo_project("deploy");
    let platform = Platform::start(Some((422, "the manifest's entrypoint isn't exported"))).await;

    let output = deploy(&root, "demo", &platform.endpoint, None).await;
    assert!(!output.status.success());
    let expected = format!("{} answered HTTP 422: the manifest's entrypoint isn't exported", platform.endpoint);
    assert!(said(&output).contains(&expected), "{}", said(&output));
    assert_eq!(platform.uploads()[0].authorization, None, "no token, no header");
}
