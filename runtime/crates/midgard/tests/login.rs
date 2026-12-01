//! `midgard login` and `logout` end to end: the binary signs in through a
//! stand-in for the platform's site, with the test as the browser, then
//! signs out. The site checks the exchange as the real one does: the code
//! it granted, the state the binary sent, and SHA-256(verifier) equal to
//! the challenge the browser brought.

mod common;

use std::collections::HashMap;
use std::convert::Infallible;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::sync::{Arc, Mutex};

use bytes::Bytes;
use http_body_util::{BodyExt, Full};
use hyper::body::Incoming;
use hyper::service::service_fn;
use hyper::{Request, Response, StatusCode};
use hyper_util::rt::TokioIo;
use sha2::{Digest, Sha256};

const CODE: &str = "1111111111111111111111111111111111111111111111111111111111111111.2222222222222222222222222222222222222222222222222222222222222222";
const TOKEN: &str = "1111111111111111111111111111111111111111111111111111111111111111.3333333333333333333333333333333333333333333333333333333333333333";

#[derive(Default)]
struct Site {
    /// What the browser brought to /dashboard/machines: state and challenge.
    authorized: Option<(String, String)>,
    exchanges: Vec<serde_json::Value>,
    logouts: Vec<Option<String>>,
}

async fn site() -> (String, Arc<Mutex<Site>>) {
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let endpoint = format!("http://127.0.0.1:{}", listener.local_addr().unwrap().port());
    let site = Arc::new(Mutex::new(Site::default()));
    let shared = Arc::clone(&site);
    tokio::spawn(async move {
        loop {
            let (stream, _) = listener.accept().await.unwrap();
            let shared = Arc::clone(&shared);
            let service = service_fn(move |request: Request<Incoming>| {
                let shared = Arc::clone(&shared);
                async move { Ok::<_, Infallible>(answer(request, &shared).await) }
            });
            tokio::spawn(hyper::server::conn::http1::Builder::new().serve_connection(TokioIo::new(stream), service));
        }
    });
    (endpoint, site)
}

async fn answer(request: Request<Incoming>, site: &Mutex<Site>) -> Response<Full<Bytes>> {
    let path = request.uri().path().to_owned();
    let authorization = request.headers().get("authorization").map(|value| value.to_str().unwrap().to_owned());
    let body = request.into_body().collect().await.unwrap().to_bytes();
    let (status, body) = match path.as_str() {
        "/api/machines/exchange" => {
            let sent: serde_json::Value = serde_json::from_slice(&body).unwrap();
            let mut site = site.lock().unwrap();
            site.exchanges.push(sent.clone());
            let (state, challenge) = site.authorized.clone().expect("the browser came first");
            let verifier = sent["verifier"].as_str().unwrap();
            let proven = hex(&Sha256::digest(verifier.as_bytes())) == challenge;
            if sent["code"] == CODE && sent["state"] == state.as_str() && proven {
                (200, serde_json::json!({"email": "joe@example.com", "token": TOKEN, "expires": 1}).to_string())
            } else {
                (400, r#"{"error":"invalid_grant"}"#.to_owned())
            }
        }
        "/api/logout" => {
            site.lock().unwrap().logouts.push(authorization);
            (204, String::new())
        }
        _ => (404, "Not found".to_owned()),
    };
    let mut response = Response::new(Full::new(Bytes::from(body)));
    *response.status_mut() = StatusCode::from_u16(status).unwrap();
    response
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

fn query(url: &str) -> HashMap<String, String> {
    let decode = |value: &str| {
        let mut bytes = Vec::new();
        let mut rest = value.as_bytes();
        while let Some((&byte, tail)) = rest.split_first() {
            if byte == b'%' {
                bytes.push(u8::from_str_radix(std::str::from_utf8(&tail[..2]).unwrap(), 16).unwrap());
                rest = &tail[2..];
            } else {
                bytes.push(byte);
                rest = tail;
            }
        }
        String::from_utf8(bytes).unwrap()
    };
    let (_, query) = url.split_once('?').unwrap();
    query.split('&').map(|pair| pair.split_once('=').unwrap()).map(|(k, v)| (k.to_owned(), decode(v))).collect()
}

/// `midgard ARGS`, away from the caller's own sign-in and settings.
fn midgard(config: &Path, args: &[&str]) -> Command {
    let mut command = Command::new(env!("CARGO_BIN_EXE_midgard"));
    command
        .args(args)
        .env_remove("MIDGARD_ENDPOINT")
        .env_remove("MIDGARD_DEPLOY_TOKEN")
        .env("HOME", config)
        .env("XDG_CONFIG_HOME", config)
        .env("APPDATA", config);
    command
}

fn credentials(config: &Path) -> PathBuf {
    let directory = if cfg!(target_os = "macos") { config.join("Library/Application Support") } else { config.into() };
    directory.join("midgard").join("credentials.json")
}

/// Starts `midgard login --no-browser` and returns it with the URL it prints.
fn start_login(config: &Path, endpoint: &str) -> (Child, String) {
    let mut child = midgard(config, &["login", "--no-browser", "--endpoint", endpoint])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
    let url = lines
        .by_ref()
        .map(Result::unwrap)
        .find_map(|line| line.trim().starts_with("http").then(|| line.trim().to_owned()))
        .expect("login prints the URL that authorizes it");
    // Keep reading, so the binary never blocks on a full pipe.
    std::thread::spawn(move || lines.for_each(drop));
    (child, url)
}

async fn get(url: &str) -> (u16, String) {
    let uri: hyper::Uri = url.parse().unwrap();
    let stream = tokio::net::TcpStream::connect(uri.authority().unwrap().as_str()).await.unwrap();
    let (mut sender, connection) = hyper::client::conn::http1::handshake(TokioIo::new(stream)).await.unwrap();
    tokio::spawn(connection);
    let target = uri.path_and_query().unwrap().as_str().to_owned();
    let request = Request::get(target).header("host", "127.0.0.1").body(Full::new(Bytes::new())).unwrap();
    let response = sender.send_request(request).await.unwrap();
    let status = response.status().as_u16();
    let body = response.into_body().collect().await.unwrap().to_bytes();
    (status, String::from_utf8_lossy(&body).into_owned())
}

async fn wait(child: Child) -> Output {
    tokio::task::spawn_blocking(move || child.wait_with_output().unwrap()).await.unwrap()
}

fn said(output: &Output) -> String {
    String::from_utf8_lossy(&output.stderr).into_owned()
}

#[tokio::test(flavor = "multi_thread")]
async fn signs_in_through_the_browser_and_out_again() {
    let config = common::scratch("login");
    let (endpoint, site) = site().await;
    let (child, url) = start_login(&config, &endpoint);

    // The browser opens the URL, where the site asks to authorize the machine.
    assert!(url.starts_with(&format!("{endpoint}/dashboard/machines?")), "{url}");
    let asked = query(&url);
    let state = asked["state"].clone();
    let callback = asked["redirect_uri"].clone();
    assert!(callback.starts_with("http://127.0.0.1:") && callback.ends_with("/callback"), "{callback}");
    assert!(!asked["name"].is_empty());
    site.lock().unwrap().authorized = Some((state.clone(), asked["code_challenge"].clone()));

    // Browsers ask for more than the callback; that doesn't end the sign-in.
    let origin = callback.trim_end_matches("/callback");
    assert_eq!(get(&format!("{origin}/favicon.ico")).await.0, 404);
    let (status, page) = get(&format!("{callback}?code={CODE}&state={state}")).await;
    assert_eq!(status, 200);
    assert!(page.contains("Midgard is connected"), "{page}");

    let output = wait(child).await;
    assert!(output.status.success(), "{}", said(&output));
    let saved: serde_json::Value = serde_json::from_slice(&std::fs::read(credentials(&config)).unwrap()).unwrap();
    assert_eq!(saved, serde_json::json!({"endpoint": endpoint, "token": TOKEN, "email": "joe@example.com"}));
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = std::fs::metadata(credentials(&config)).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600, "only its owner reads the token");
    }

    let output = midgard(&config, &["logout"]).output().unwrap();
    assert!(output.status.success(), "{}", said(&output));
    assert!(String::from_utf8_lossy(&output.stdout).contains(&format!("signed out of {endpoint} as joe@example.com")));
    assert_eq!(site.lock().unwrap().logouts, [Some(format!("Bearer {TOKEN}"))], "the token is revoked");
    assert!(!credentials(&config).exists());

    let output = midgard(&config, &["logout"]).output().unwrap();
    assert!(output.status.success());
    assert_eq!(String::from_utf8_lossy(&output.stdout).trim(), "not signed in");
}

#[tokio::test(flavor = "multi_thread")]
async fn refuses_a_callback_for_another_sign_in() {
    let config = common::scratch("login");
    let (endpoint, site) = site().await;
    let (child, url) = start_login(&config, &endpoint);
    let callback = query(&url)["redirect_uri"].clone();

    let (status, page) = get(&format!("{callback}?code={CODE}&state={}", "f".repeat(64))).await;
    assert_eq!(status, 400);
    assert!(page.contains("invalid"), "{page}");

    let output = wait(child).await;
    assert!(!output.status.success());
    assert!(said(&output).contains("the browser came back with an invalid sign-in"), "{}", said(&output));
    assert!(site.lock().unwrap().exchanges.is_empty(), "nothing is exchanged");
    assert!(!credentials(&config).exists());
}
