//! `midgard login` and `midgard logout` (RFD0010): sign this machine in to
//! the hosted platform through the browser, as `mix midgard.login` does,
//! and save the sign-in where both find it.
//!
//! It is the authorization-code flow with PKCE, the platform's way: the
//! binary listens on 127.0.0.1 for one callback, the browser asks the
//! signed-in user to authorize this machine and redirects there with a
//! code, and the binary trades the code and the verifier for a token.

use std::convert::Infallible;
use std::io;
use std::path::Path;
use std::time::Duration;

use bytes::Bytes;
use http::{Method, Request, Response, StatusCode, header};
use http_body_util::{BodyExt, Full};
use hyper::body::Incoming;
use hyper::service::service_fn;
use hyper_util::rt::TokioIo;
use serde::Deserialize;
use sha2::{Digest, Sha256};
use tokio::net::TcpListener;
use tokio::sync::mpsc;

use crate::platform::{self, Credentials, Endpoint, error_chain};

/// How long the browser has to come back.
pub const CALLBACK_TIMEOUT: Duration = Duration::from_secs(5 * 60);
const EXCHANGE_TIMEOUT: Duration = Duration::from_secs(15);
const LOGOUT_TIMEOUT: Duration = Duration::from_secs(10);
/// The platform shows at most this much of the machine's name.
const MAX_MACHINE_NAME: usize = 80;

#[derive(Debug, thiserror::Error)]
pub enum LoginError {
    #[error("can't listen for the browser on 127.0.0.1: {0}")]
    Listen(io::Error),
    #[error("nobody authorized this machine within 5 minutes; run midgard login to try again")]
    TimedOut,
    #[error("the browser came back with an invalid sign-in; run midgard login to try again")]
    InvalidCallback,
    #[error("{0}")]
    Client(String),
    #[error("can't reach {endpoint}: {reason}")]
    Unreachable { endpoint: Endpoint, reason: String },
    #[error("{endpoint} refused the sign-in with HTTP {status}: {body}")]
    Refused { endpoint: Endpoint, status: u16, body: String },
}

/// A sign-in under way: the URL that authorizes it, and the callback it
/// waits for.
pub struct Login {
    endpoint: Endpoint,
    url: String,
    state: String,
    verifier: String,
    listener: TcpListener,
}

impl Login {
    /// Listens for the callback and makes the URL that authorizes `machine`.
    pub async fn start(endpoint: &Endpoint, machine: &str) -> Result<Login, LoginError> {
        let listener = TcpListener::bind("127.0.0.1:0").await.map_err(LoginError::Listen)?;
        let port = listener.local_addr().map_err(LoginError::Listen)?.port();
        let (state, verifier) = (random_hex(), random_hex());
        let challenge = hex(&Sha256::digest(verifier.as_bytes()));
        let callback = format!("http://127.0.0.1:{port}/callback");
        let query =
            [("redirect_uri", callback.as_str()), ("state", &state), ("code_challenge", &challenge), ("name", machine)]
                .iter()
                .map(|(key, value)| format!("{key}={}", percent_encode(value)))
                .collect::<Vec<_>>()
                .join("&");
        let url = format!("{endpoint}/dashboard/machines?{query}");
        Ok(Login { endpoint: endpoint.clone(), url, state, verifier, listener })
    }

    pub fn url(&self) -> &str {
        &self.url
    }

    /// Waits for the browser's callback, then trades its code for a token.
    pub async fn finish(self) -> Result<Credentials, LoginError> {
        let code = tokio::time::timeout(CALLBACK_TIMEOUT, callback(self.listener, &self.state))
            .await
            .map_err(|_| LoginError::TimedOut)??;
        exchange(&self.endpoint, &code, &self.state, &self.verifier).await
    }
}

/// Serves 127.0.0.1 until a request comes to `/callback`: with the state
/// this sign-in sent and a code, it is the authorization; anything else
/// there fails the sign-in. Other paths, such as `/favicon.ico`, get a 404.
async fn callback(listener: TcpListener, state: &str) -> Result<String, LoginError> {
    let (outcomes, mut outcome) = mpsc::channel::<Result<String, LoginError>>(1);
    loop {
        tokio::select! {
            Some(result) = outcome.recv() => return result,
            accepted = listener.accept() => {
                let Ok((stream, _)) = accepted else { continue };
                let (outcomes, state) = (outcomes.clone(), state.to_owned());
                let service = service_fn(move |request: Request<Incoming>| {
                    let page = answer_callback(&request, &state, &outcomes);
                    async move { Ok::<_, Infallible>(page) }
                });
                tokio::spawn(hyper::server::conn::http1::Builder::new().serve_connection(TokioIo::new(stream), service));
            }
        }
    }
}

fn answer_callback(
    request: &Request<Incoming>,
    state: &str,
    outcomes: &mpsc::Sender<Result<String, LoginError>>,
) -> Response<Full<Bytes>> {
    if request.method() != Method::GET || request.uri().path() != "/callback" {
        return page(StatusCode::NOT_FOUND, "Not found.");
    }
    let query = request.uri().query().unwrap_or_default();
    let code = query_value(query, "code").filter(|_| query_value(query, "state").as_deref() == Some(state));
    match code {
        Some(code) if !code.is_empty() => {
            let _ = outcomes.try_send(Ok(code));
            page(StatusCode::OK, "Midgard is connected. You can close this tab and return to the terminal.")
        }
        _ => {
            let _ = outcomes.try_send(Err(LoginError::InvalidCallback));
            page(StatusCode::BAD_REQUEST, "The sign-in response was invalid. Return to the terminal and try again.")
        }
    }
}

fn page(status: StatusCode, message: &str) -> Response<Full<Bytes>> {
    let body = format!("<!doctype html><meta charset=utf-8><title>Midgard</title><p>{message}</p>");
    let mut response = Response::new(Full::new(Bytes::from(body)));
    *response.status_mut() = status;
    let headers = response.headers_mut();
    headers.insert(header::CONTENT_TYPE, "text/html; charset=utf-8".parse().unwrap());
    headers.insert(header::CACHE_CONTROL, "no-store".parse().unwrap());
    response
}

#[derive(Deserialize)]
struct Exchanged {
    token: String,
    email: String,
}

async fn exchange(endpoint: &Endpoint, code: &str, state: &str, verifier: &str) -> Result<Credentials, LoginError> {
    let body = serde_json::json!({"code": code, "state": state, "verifier": verifier}).to_string();
    let request = Request::builder()
        .method(Method::POST)
        .uri(endpoint.url("/api/machines/exchange"))
        .header(header::CONTENT_TYPE, "application/json")
        .body(Full::new(Bytes::from(body)))
        .expect("a well-formed request");
    let (status, body) = send(endpoint, request, EXCHANGE_TIMEOUT).await?;
    let refused = || LoginError::Refused {
        endpoint: endpoint.clone(),
        status: status.as_u16(),
        body: String::from_utf8_lossy(&body).chars().take(512).collect(),
    };
    if !status.is_success() {
        return Err(refused());
    }
    let exchanged: Exchanged = serde_json::from_slice(&body).map_err(|_| refused())?;
    Ok(Credentials { endpoint: endpoint.to_string(), token: exchanged.token, email: exchanged.email })
}

async fn send(
    endpoint: &Endpoint,
    request: Request<Full<Bytes>>,
    timeout: Duration,
) -> Result<(StatusCode, Bytes), LoginError> {
    let client = platform::client().map_err(LoginError::Client)?;
    let unreachable = |reason: String| LoginError::Unreachable { endpoint: endpoint.clone(), reason };
    let response = tokio::time::timeout(timeout, client.request(request))
        .await
        .map_err(|_| unreachable(format!("no answer within {} s", timeout.as_secs())))?
        .map_err(|error| unreachable(error_chain(&error)))?;
    let status = response.status();
    let body = response.into_body().collect().await.map_err(|error| unreachable(error.to_string()))?.to_bytes();
    Ok((status, body))
}

/// What `logout` did.
#[derive(Debug)]
pub enum LoggedOut {
    NotSignedIn,
    /// The sign-in is forgotten; `revoked` says whether the platform also
    /// revoked its token, which it can't when it is unreachable.
    Forgot {
        credentials: Credentials,
        revoked: bool,
    },
}

/// Asks the platform to revoke the saved sign-in's token, then forgets it
/// either way, as `mix midgard.logout` does.
pub async fn logout(path: &Path) -> io::Result<LoggedOut> {
    let Some(credentials) = Credentials::read(path) else {
        return match std::fs::remove_file(path) {
            Ok(()) => Ok(LoggedOut::NotSignedIn),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(LoggedOut::NotSignedIn),
            Err(error) => Err(error),
        };
    };
    let revoked = match credentials.endpoint.parse::<Endpoint>() {
        Ok(endpoint) => revoke(&endpoint, &credentials.token).await,
        Err(_) => false,
    };
    std::fs::remove_file(path)?;
    Ok(LoggedOut::Forgot { credentials, revoked })
}

async fn revoke(endpoint: &Endpoint, token: &str) -> bool {
    let request = Request::builder()
        .method(Method::POST)
        .uri(endpoint.url("/api/logout"))
        .header(header::AUTHORIZATION, format!("Bearer {token}"))
        .header(header::CONTENT_TYPE, "application/json")
        .body(Full::new(Bytes::from_static(b"{}")))
        .expect("a well-formed request");
    matches!(send(endpoint, request, LOGOUT_TIMEOUT).await, Ok((status, _)) if status.is_success())
}

/// This machine's name, as the platform shows it when asking to authorize it.
pub fn machine_name() -> String {
    let from_command = || {
        let output = std::process::Command::new("hostname").output().ok()?;
        output.status.success().then(|| String::from_utf8_lossy(&output.stdout).into_owned())
    };
    let name = if cfg!(windows) {
        std::env::var("COMPUTERNAME").ok()
    } else {
        std::fs::read_to_string("/proc/sys/kernel/hostname").ok().or_else(from_command)
    };
    let name = name.map(|name| name.trim().to_owned()).filter(|name| !name.is_empty());
    name.unwrap_or_else(|| "this machine".into()).chars().take(MAX_MACHINE_NAME).collect()
}

/// Opens `url` in the user's browser.
pub fn open_browser(url: &str) -> io::Result<()> {
    use std::process::{Command, Stdio};
    let mut command = if cfg!(target_os = "macos") {
        Command::new("open")
    } else if cfg!(windows) {
        // Not `cmd /c start`: cmd would split the URL at each `&`.
        let mut command = Command::new("rundll32");
        command.arg("url.dll,FileProtocolHandler");
        command
    } else {
        Command::new("xdg-open")
    };
    let status = command.arg(url).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).status()?;
    if status.success() { Ok(()) } else { Err(io::Error::other(format!("it exited with {status}"))) }
}

/// 32 random bytes in lowercase hex, as the platform wants states and verifiers.
fn random_hex() -> String {
    let mut bytes = [0u8; 32];
    getrandom::fill(&mut bytes).expect("the system's random number generator");
    hex(&bytes)
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

/// Percent-encodes everything but RFC 3986's unreserved characters.
fn percent_encode(value: &str) -> String {
    let mut encoded = String::with_capacity(value.len());
    for byte in value.bytes() {
        if byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'.' | b'_' | b'~') {
            encoded.push(byte as char);
        } else {
            encoded.push_str(&format!("%{byte:02X}"));
        }
    }
    encoded
}

/// The first value of `key` in a query string, decoded as a form would be.
fn query_value(query: &str, key: &str) -> Option<String> {
    let (_, value) = query.split('&').filter_map(|pair| pair.split_once('=')).find(|(name, _)| *name == key)?;
    Some(percent_decode(value))
}

/// Decodes `%XX` and `+`; a `%` without two hex digits stays as it is.
fn percent_decode(value: &str) -> String {
    let bytes = value.as_bytes();
    let mut decoded = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        let escaped = bytes
            .get(i + 1..i + 3)
            .filter(|digits| digits.iter().all(u8::is_ascii_hexdigit))
            .map(|digits| u8::from_str_radix(std::str::from_utf8(digits).unwrap(), 16).unwrap());
        match (bytes[i], escaped) {
            (b'%', Some(byte)) => {
                decoded.push(byte);
                i += 3;
            }
            (b'+', _) => {
                decoded.push(b' ');
                i += 1;
            }
            (byte, _) => {
                decoded.push(byte);
                i += 1;
            }
        }
    }
    String::from_utf8_lossy(&decoded).into_owned()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_and_decodes_query_values() {
        assert_eq!(percent_encode("http://127.0.0.1:5/callback"), "http%3A%2F%2F127.0.0.1%3A5%2Fcallback");
        assert_eq!(percent_encode("Leo's Mac"), "Leo%27s%20Mac");
        let query = "state=abc&code=k.s%2Bt&name=Leo%27s+Mac&bad=%zz&sign=%+f&end=%4";
        assert_eq!(query_value(query, "code").as_deref(), Some("k.s+t"));
        assert_eq!(query_value(query, "name").as_deref(), Some("Leo's Mac"));
        assert_eq!(query_value(query, "bad").as_deref(), Some("%zz"));
        assert_eq!(query_value(query, "sign").as_deref(), Some("% f"), "a sign isn't a hex digit");
        assert_eq!(query_value(query, "end").as_deref(), Some("%4"));
        assert_eq!(query_value(query, "missing"), None);
    }

    #[test]
    fn makes_states_and_verifiers_the_platform_takes() {
        let (state, verifier) = (random_hex(), random_hex());
        let is_hex64 =
            |text: &str| text.len() == 64 && text.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b));
        assert!(is_hex64(&state) && is_hex64(&verifier) && state != verifier);
        // The platform hashes the verifier's text, not the bytes it encodes.
        assert_eq!(hex(&Sha256::digest(b"abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    }

    #[test]
    fn names_the_machine() {
        let name = machine_name();
        assert!(!name.is_empty() && name.chars().count() <= MAX_MACHINE_NAME && !name.ends_with('\n'));
    }
}
