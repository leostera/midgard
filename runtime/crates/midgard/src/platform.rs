//! The hosted platform as the binary's clients see it: where it is, the
//! sign-in saved for it, and an HTTPS client that trusts what the system
//! trusts. `deploy` and `login` share these.

use std::fmt;
use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::str::FromStr;

use bytes::Bytes;
use http::Uri;
use http_body_util::Full;
use hyper_util::client::legacy::Client;
use hyper_util::client::legacy::connect::HttpConnector;
use hyper_util::rt::TokioExecutor;
use serde::{Deserialize, Serialize};

/// The hosted platform, where deploys and sign-ins go unless told otherwise.
pub const PUBLIC_HOST: &str = "midgard.leostera.dev";
pub const PUBLIC_ENDPOINT: &str = "https://midgard.leostera.dev";

#[derive(Debug, thiserror::Error)]
#[error("{0}")]
pub struct EndpointError(String);

/// Where the platform is: an HTTPS origin, or an HTTP one on this machine.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Endpoint {
    https: bool,
    host: String,
    port: Option<u16>,
}

impl Endpoint {
    pub fn public() -> Endpoint {
        Endpoint { https: true, host: PUBLIC_HOST.into(), port: None }
    }

    pub fn host(&self) -> &str {
        &self.host
    }

    pub fn is_public(&self) -> bool {
        self.host == PUBLIC_HOST
    }

    fn is_loopback(&self) -> bool {
        matches!(self.host.as_str(), "localhost" | "127.0.0.1")
    }

    /// The public platform and this machine take anonymous deploys; anywhere
    /// else needs a token.
    pub fn needs_token(&self) -> bool {
        !(self.is_public() || self.is_loopback())
    }

    /// `path`, which starts with `/`, on this endpoint.
    pub fn url(&self, path: &str) -> Uri {
        format!("{self}{path}").parse().expect("an endpoint and a path make a URI")
    }
}

/// Printed as `mix midgard.login` saves it, the form credentials name: the
/// default port left out, no trailing slash.
impl fmt::Display for Endpoint {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}://{}", if self.https { "https" } else { "http" }, self.host)?;
        match self.port {
            Some(port) => write!(f, ":{port}"),
            None => Ok(()),
        }
    }
}

impl FromStr for Endpoint {
    type Err = EndpointError;

    fn from_str(input: &str) -> Result<Endpoint, EndpointError> {
        let bad =
            || EndpointError(format!("{input:?} isn't an endpoint: expected an origin, such as {PUBLIC_ENDPOINT}"));
        let uri: Uri = input.parse().map_err(|_| bad())?;
        let https = match uri.scheme_str() {
            Some("https") => true,
            Some("http") => false,
            _ => return Err(bad()),
        };
        let authority = uri.authority().ok_or_else(bad)?;
        let bare = !authority.as_str().contains('@') && matches!(uri.path(), "" | "/") && uri.query().is_none();
        if !bare || input.contains('#') {
            return Err(bad());
        }
        let default_port = if https { 443 } else { 80 };
        let port = authority.port_u16().filter(|port| *port != default_port);
        let endpoint = Endpoint { https, host: authority.host().to_ascii_lowercase(), port };
        if !https && !endpoint.is_loopback() {
            return Err(EndpointError(format!(
                "{input}: plain HTTP is only for this machine (localhost or 127.0.0.1); use https://"
            )));
        }
        Ok(endpoint)
    }
}

/// A sign-in: a token for one endpoint, and whose it is.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Credentials {
    pub endpoint: String,
    pub token: String,
    pub email: String,
}

impl Credentials {
    /// Where the sign-in is saved, shared with `mix midgard.login`:
    /// `credentials.json` in Erlang's `filename:basedir(user_config, "midgard")`.
    pub fn path() -> Option<PathBuf> {
        let env = |name: &str| std::env::var_os(name).filter(|value| !value.is_empty()).map(PathBuf::from);
        let directory = if cfg!(windows) {
            env("APPDATA")?
        } else if cfg!(target_os = "macos") {
            env("HOME")?.join("Library/Application Support")
        } else {
            env("XDG_CONFIG_HOME").or_else(|| env("HOME").map(|home| home.join(".config")))?
        };
        Some(directory.join("midgard").join("credentials.json"))
    }

    /// The saved sign-in, if there is a readable one.
    pub fn read(path: &Path) -> Option<Credentials> {
        serde_json::from_slice(&fs::read(path).ok()?).ok()
    }

    /// The token saved for exactly this endpoint, if any.
    pub fn token_for(path: &Path, endpoint: &Endpoint) -> Option<String> {
        Credentials::read(path).filter(|saved| saved.endpoint == endpoint.to_string()).map(|saved| saved.token)
    }

    /// Replaces the saved sign-in in one rename. On Unix the directory is
    /// private and the file is created readable by its owner only, so the
    /// token is never readable by anyone else, even while it is written.
    pub fn write(&self, path: &Path) -> io::Result<()> {
        let directory = path.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
        fs::create_dir_all(directory)?;
        let staged = directory.join(format!(".credentials.{}.tmp", std::process::id()));
        let mut options = fs::OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
            fs::set_permissions(directory, fs::Permissions::from_mode(0o700))?;
            options.mode(0o600);
        }
        let _ = fs::remove_file(&staged);
        let written = options.open(&staged).and_then(|mut file| {
            file.write_all(&serde_json::to_vec(self).expect("credentials JSON"))?;
            file.sync_all()
        });
        match written.and_then(|()| fs::rename(&staged, path)) {
            Ok(()) => Ok(()),
            Err(error) => {
                let _ = fs::remove_file(&staged);
                Err(error)
            }
        }
    }
}

pub(crate) type HttpsClient = Client<hyper_rustls::HttpsConnector<HttpConnector>, Full<Bytes>>;

/// An HTTP and HTTPS client trusting the system's certificates.
pub(crate) fn client() -> Result<HttpsClient, String> {
    let connector = hyper_rustls::HttpsConnectorBuilder::new()
        .with_native_roots()
        .map_err(|error| format!("can't read the system's certificates: {error}"))?
        .https_or_http()
        .enable_http1()
        .build();
    Ok(Client::builder(TokioExecutor::new()).build(connector))
}

/// An error and its causes, which is where hyper keeps the useful part.
pub(crate) fn error_chain(error: &dyn std::error::Error) -> String {
    let mut text = error.to_string();
    let mut source = error.source();
    while let Some(cause) = source {
        text.push_str(": ");
        text.push_str(&cause.to_string());
        source = cause.source();
    }
    text
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn takes_origins_and_prints_them_as_saved_credentials_do() {
        let parse = |input: &str| input.parse::<Endpoint>().map(|e| e.to_string()).map_err(|e| e.to_string());
        assert_eq!(parse("https://midgard.leostera.dev").unwrap(), "https://midgard.leostera.dev");
        assert_eq!(parse("https://midgard.leostera.dev:443/").unwrap(), "https://midgard.leostera.dev");
        assert_eq!(parse("https://Example.com:8443").unwrap(), "https://example.com:8443");
        assert_eq!(parse("http://127.0.0.1:4000").unwrap(), "http://127.0.0.1:4000");
        assert_eq!(parse("http://localhost").unwrap(), "http://localhost");
        assert!(parse("http://example.com").unwrap_err().contains("plain HTTP is only for this machine"));
        for bad in [
            "midgard.leostera.dev",
            "ftp://example.com",
            "https://example.com/api",
            "https://u:p@example.com",
            "https://example.com/?q=1",
            "https://example.com#top",
        ] {
            assert!(parse(bad).unwrap_err().contains("isn't an endpoint"), "{bad}");
        }
    }

    #[test]
    fn only_remote_platforms_need_a_token() {
        let needs = |input: &str| input.parse::<Endpoint>().unwrap().needs_token();
        assert!(!needs("https://midgard.leostera.dev"));
        assert!(!needs("http://127.0.0.1:4000"));
        assert!(needs("https://midgard.example.com"));
    }

    #[test]
    fn reads_the_token_saved_for_the_same_endpoint_only() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("credentials.json");
        fs::write(
            &path,
            r#"{"endpoint": "https://midgard.leostera.dev", "token": "secret", "email": "joe@example.com"}"#,
        )
        .unwrap();
        assert_eq!(Credentials::token_for(&path, &Endpoint::public()).as_deref(), Some("secret"));
        assert_eq!(Credentials::token_for(&path, &"https://example.com".parse().unwrap()), None);
        assert_eq!(Credentials::token_for(&root.path().join("missing.json"), &Endpoint::public()), None);
    }

    #[test]
    fn saves_a_sign_in_mix_midgard_login_reads() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("midgard").join("credentials.json");
        let saved =
            Credentials { endpoint: PUBLIC_ENDPOINT.into(), token: "a.b".into(), email: "joe@example.com".into() };
        saved.write(&path).unwrap();
        saved.write(&path).unwrap();
        let json: serde_json::Value = serde_json::from_slice(&fs::read(&path).unwrap()).unwrap();
        assert_eq!(json, serde_json::json!({"endpoint": PUBLIC_ENDPOINT, "token": "a.b", "email": "joe@example.com"}));
        assert_eq!(Credentials::read(&path), Some(saved));
        let entries: Vec<_> = fs::read_dir(path.parent().unwrap()).unwrap().map(|e| e.unwrap().file_name()).collect();
        assert_eq!(entries, ["credentials.json"], "nothing staged is left behind");
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = |path: &Path| fs::metadata(path).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode(&path), 0o600);
            assert_eq!(mode(path.parent().unwrap()), 0o700);
        }
    }
}
