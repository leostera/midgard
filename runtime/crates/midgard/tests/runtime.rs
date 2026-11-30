//! The runtime end to end: real Erlang workers compiled with erlc, a real
//! libbeam Engine, and HTTP through the traffic sockets and control API.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::{Duration, Instant};

use bytes::Bytes;
use http::{HeaderMap, Method, Request, StatusCode};
use http_body_util::{BodyExt, Full};
use hyper_util::client::legacy::Client;
use hyper_util::client::legacy::connect::HttpConnector;
use hyper_util::rt::TokioExecutor;
use midgard::config::SocketConfig;
use midgard::names::Sha256;
use midgard::serve::{ControlAddress, Runtime, ServeOptions};
use serde_json::{Value, json};

const TOKEN: &str = "a-test-token-that-is-long-enough-to-pass";

struct Beams {
    demo_v1: Vec<u8>,
    demo_v2: Vec<u8>,
    fragile: Vec<u8>,
    broken: Vec<u8>,
    raw: Vec<u8>,
}

fn scratch() -> PathBuf {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!(
        "runtime-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

fn beams() -> &'static Beams {
    static BEAMS: OnceLock<Beams> = OnceLock::new();
    BEAMS.get_or_init(|| {
        let root = scratch();
        let compile = |name: &str, defines: &[&str], variant: &str| {
            let out = root.join(variant);
            std::fs::create_dir_all(&out).unwrap();
            let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures").join(format!("{name}.erl"));
            let status = Command::new("erlc")
                .arg("+deterministic")
                .args(defines)
                .arg("-o")
                .arg(&out)
                .arg(&source)
                .status()
                .expect("erlc (OTP 29) must be on PATH to compile the test workers");
            assert!(status.success(), "erlc failed for {}", source.display());
            std::fs::read(out.join(format!("{name}.beam"))).unwrap()
        };
        Beams {
            demo_v1: compile("demo", &["-DVERSION=1"], "v1"),
            demo_v2: compile("demo", &["-DVERSION=2"], "v2"),
            fragile: compile("fragile", &[], "fragile"),
            broken: compile("broken", &[], "broken"),
            raw: compile("raw", &[], "raw"),
        }
    })
}

/// Writes a `.midgard` directory as Packer would.
fn artifact(entry: &str, protocol: &str, beam: &[u8]) -> PathBuf {
    let dir = scratch().join(format!("{entry}.midgard"));
    std::fs::create_dir_all(dir.join("modules")).unwrap();
    std::fs::write(dir.join("modules").join(format!("{entry}.beam")), beam).unwrap();
    let manifest = json!({
        "format": "midgard.beam",
        "format_version": 1,
        "application": "fixture",
        "entrypoint": {"module": entry, "function": "handle", "arity": 1, "protocol": protocol},
        "compiler": {"elixir_version": "1.21.0", "otp_release": "29"},
        "target": {"runtime": "libbeam", "contract": "provisional-isolate-v1", "execution": "not_verified"},
        "dependencies": [],
        "modules": [{
            "name": entry,
            "owner": "fixture",
            "path": format!("modules/{entry}.beam"),
            "size": beam.len(),
            "sha256": Sha256::of(beam).to_string(),
        }],
        "required_capabilities": [],
    });
    std::fs::write(dir.join("manifest.json"), manifest.to_string()).unwrap();
    dir
}

struct Response {
    status: StatusCode,
    headers: HeaderMap,
    body: Bytes,
}

impl Response {
    fn text(&self) -> String {
        String::from_utf8_lossy(&self.body).into_owned()
    }
    fn json(&self) -> Value {
        serde_json::from_slice(&self.body).unwrap_or(Value::Null)
    }
}

struct Harness {
    runtime: Option<Runtime>,
    client: Client<HttpConnector, Full<Bytes>>,
}

impl Harness {
    async fn start(workers: &[&str]) -> Harness {
        Harness::with(ServeOptions {
            listen: workers
                .iter()
                .map(|worker| SocketConfig { address: "127.0.0.1:0".into(), worker: worker.parse().unwrap() })
                .collect(),
            ..ServeOptions::default()
        })
        .await
    }

    async fn with(options: ServeOptions) -> Harness {
        let options = ServeOptions {
            control: options.control.or(Some(ControlAddress::Tcp("127.0.0.1:0".into()))),
            control_token: Some(TOKEN.into()),
            engine_threads: 2,
            ..options
        };
        let runtime = Runtime::start(options).await.expect("runtime starts");
        Harness { runtime: Some(runtime), client: Client::builder(TokioExecutor::new()).build_http() }
    }

    fn runtime(&self) -> &Runtime {
        self.runtime.as_ref().unwrap()
    }

    fn url(&self, worker: &str, path: &str) -> String {
        let socket = self.runtime().sockets.iter().find(|s| s.worker.as_str() == worker).expect("a socket");
        format!("http://{}{path}", socket.address)
    }

    async fn send(&self, method: Method, url: &str, headers: &[(&str, &str)], body: impl Into<Bytes>) -> Response {
        let mut request = Request::builder().method(method).uri(url);
        for (name, value) in headers {
            request = request.header(*name, *value);
        }
        let response = self.client.request(request.body(Full::new(body.into())).unwrap()).await.expect("a response");
        let (parts, body) = response.into_parts();
        Response { status: parts.status, headers: parts.headers, body: body.collect().await.unwrap().to_bytes() }
    }

    async fn get(&self, worker: &str, path: &str) -> Response {
        self.send(Method::GET, &self.url(worker, path), &[], Bytes::new()).await
    }

    async fn control(&self, method: Method, path: &str, body: impl Into<Bytes>) -> Response {
        let url = format!("http://{}{path}", self.runtime().control.as_ref().unwrap());
        let bearer = format!("Bearer {TOKEN}");
        self.send(method, &url, &[("authorization", &bearer)], body).await
    }

    /// The client half of a content-hash deploy: PUT, upload what's missing, PUT.
    async fn deploy(&self, worker: &str, artifact: &Path, settings: Value) -> Response {
        let manifest: Value = serde_json::from_slice(&std::fs::read(artifact.join("manifest.json")).unwrap()).unwrap();
        let mut body = json!({"manifest": manifest});
        if let Value::Object(settings) = settings {
            body.as_object_mut().unwrap().extend(settings);
        }
        let path = format!("/v1/workers/{worker}");
        let response = self.control(Method::PUT, &path, body.to_string()).await;
        if response.status != StatusCode::CONFLICT {
            return response;
        }
        let missing = response.json()["error"]["missing"].as_array().unwrap().clone();
        for sha256 in missing {
            let sha256 = sha256.as_str().unwrap();
            let record = manifest["modules"].as_array().unwrap().iter().find(|m| m["sha256"] == sha256).unwrap();
            let beam = std::fs::read(artifact.join(record["path"].as_str().unwrap())).unwrap();
            let uploaded = self.control(Method::PUT, &format!("/v1/modules/{sha256}"), beam).await;
            assert_eq!(uploaded.status, StatusCode::CREATED, "{}", uploaded.text());
        }
        self.control(Method::PUT, &path, body.to_string()).await
    }

    async fn worker_status(&self, worker: &str) -> Value {
        self.control(Method::GET, &format!("/v1/workers/{worker}"), Bytes::new()).await.json()
    }

    async fn stop(mut self) {
        self.runtime.take().unwrap().shutdown().await;
    }
}

#[tokio::test(flavor = "multi_thread")]
async fn serves_a_config() {
    let dir = scratch();
    let app = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    let config = dir.join("midgard.json");
    let json = json!({
        "compatibilityDate": "2026-11-29",
        "workers": {"app": {"artifact": app}},
        "sockets": [{"address": "127.0.0.1:0", "worker": "app"}],
    });
    std::fs::write(&config, json.to_string()).unwrap();
    let harness = Harness::with(ServeOptions { config: Some(config), ..ServeOptions::default() }).await;
    let ready: Value = serde_json::from_str(&harness.runtime().ready_line()).unwrap();
    assert_eq!(ready["ready"], true);
    assert_eq!(ready["sockets"][0]["worker"], "app");

    let root = harness.get("app", "/").await;
    assert_eq!((root.status, root.text().as_str()), (StatusCode::OK, "v1"));
    assert_eq!(root.headers["content-type"], "text/plain; charset=utf-8");
    assert_eq!(root.headers["x-midgard-request-id"].len(), 16);
    let echo = harness.send(Method::POST, &harness.url("app", "/echo"), &[], "ping").await;
    assert_eq!(echo.text(), "ping");
    assert_eq!(harness.get("app", "/query?a=1&b=2").await.text(), "a=1&b=2");
    let header = harness.send(Method::GET, &harness.url("app", "/header?x-test"), &[("X-Test", "yes")], "").await;
    assert_eq!(header.text(), "yes");
    assert_eq!(harness.get("app", "/status?418").await.status, StatusCode::IM_A_TEAPOT);
    assert_eq!(harness.get("app", "/missing").await.status, StatusCode::NOT_FOUND);

    let big = harness.send(Method::POST, &harness.url("app", "/echo"), &[], vec![b'x'; 40_000]).await;
    assert_eq!(big.status, StatusCode::PAYLOAD_TOO_LARGE);
    let shouty = harness.send(Method::GET, &harness.url("app", "/"), &[("x_under", "1")], "").await;
    assert_eq!(shouty.status, StatusCode::BAD_REQUEST, "{}", shouty.text());
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn deploys_by_content_hash() {
    let harness = Harness::start(&["app"]).await;
    assert_eq!(harness.get("app", "/").await.status, StatusCode::SERVICE_UNAVAILABLE);
    let v1 = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    let v2 = artifact("demo", "midgard.bytes.v1", &beams().demo_v2);

    let manifest: Value = serde_json::from_slice(&std::fs::read(v1.join("manifest.json")).unwrap()).unwrap();
    let first = harness.control(Method::PUT, "/v1/workers/app", json!({"manifest": manifest}).to_string()).await;
    assert_eq!(first.status, StatusCode::CONFLICT);
    assert_eq!(first.json()["error"]["missing"][0], manifest["modules"][0]["sha256"]);

    let created = harness.deploy("app", &v1, json!({})).await;
    assert_eq!(created.status, StatusCode::CREATED, "{}", created.text());
    assert_eq!(created.json()["result"], "created");
    assert_eq!(harness.get("app", "/").await.text(), "v1");

    let unchanged = harness.deploy("app", &v1, json!({})).await;
    assert_eq!((unchanged.status, unchanged.json()["result"].clone()), (StatusCode::OK, json!("unchanged")));
    let relimited = harness.deploy("app", &v1, json!({"limits": {"requestTimeoutMs": 5000}})).await;
    assert_eq!(relimited.json()["result"], "replaced", "new settings make a new Isolate");

    let replaced = harness.deploy("app", &v2, json!({})).await;
    assert_eq!(replaced.status, StatusCode::OK, "{}", replaced.text());
    assert_eq!(replaced.json()["previous"], created.json()["version"]);
    assert_eq!(harness.get("app", "/").await.text(), "v2");

    let wrong = harness.control(Method::PUT, &format!("/v1/modules/{}", Sha256::of(b"other")), "bytes").await;
    assert_eq!(
        (wrong.status, wrong.json()["error"]["code"].clone()),
        (StatusCode::BAD_REQUEST, json!("invalid_module"))
    );

    let status = harness.worker_status("app").await;
    assert_eq!(status["state"], "live");
    assert_eq!(status["version"], replaced.json()["version"]);
    assert_eq!(status["stats"]["responses"], 2, "counters survive replacements: {status}");

    assert_eq!(harness.control(Method::DELETE, "/v1/workers/app", "").await.status, StatusCode::NO_CONTENT);
    assert_eq!(harness.get("app", "/").await.status, StatusCode::SERVICE_UNAVAILABLE);
    assert_eq!(harness.control(Method::DELETE, "/v1/workers/app", "").await.status, StatusCode::NOT_FOUND);
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn refuses_versions_that_cannot_load_or_answer() {
    let harness = Harness::start(&["app"]).await;
    assert_eq!(
        harness.deploy("app", &artifact("demo", "midgard.bytes.v1", &beams().demo_v1), json!({})).await.status,
        StatusCode::CREATED
    );

    let garbage = harness.deploy("app", &artifact("garbage", "midgard.bytes.v1", b"not a BEAM file"), json!({})).await;
    assert_eq!(garbage.status, StatusCode::UNPROCESSABLE_ENTITY, "{}", garbage.text());
    assert_eq!(garbage.json()["error"]["code"], "load_failed");
    assert!(garbage.text().contains("stage="), "libbeam's diagnostic: {}", garbage.text());

    let broken = harness.deploy("app", &artifact("broken", "midgard.bytes.v1", &beams().broken), json!({})).await;
    assert_eq!(broken.status, StatusCode::UNPROCESSABLE_ENTITY, "{}", broken.text());
    assert_eq!(broken.json()["error"]["code"], "probe_failed");

    let fragile = harness.deploy("app", &artifact("fragile", "midgard.bytes.v1", &beams().fragile), json!({})).await;
    assert_eq!(fragile.status, StatusCode::UNPROCESSABLE_ENTITY, "{}", fragile.text());
    assert_eq!(fragile.json()["error"]["code"], "probe_failed");
    assert!(fragile.text().contains("the probe (GET /) failed"), "{}", fragile.text());

    assert_eq!(harness.get("app", "/").await.text(), "v1", "the live version keeps serving");
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn maps_worker_failures_to_http() {
    let harness = Harness::start(&["app"]).await;
    let app = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    harness.deploy("app", &app, json!({"limits": {"requestTimeoutMs": 300}})).await;

    assert_eq!(harness.get("app", "/crash").await.status, StatusCode::BAD_GATEWAY);
    assert_eq!(harness.get("app", "/garbage").await.status, StatusCode::BAD_GATEWAY);
    let started = Instant::now();
    let parked = harness.get("app", "/park").await;
    assert_eq!(parked.status, StatusCode::GATEWAY_TIMEOUT);
    assert!(started.elapsed() < Duration::from_secs(5), "{:?}", started.elapsed());
    assert_eq!(harness.get("app", "/").await.text(), "v1", "a cancelled call leaves the worker serving");

    let stats = harness.worker_status("app").await["stats"].clone();
    assert_eq!((stats["failures"].as_u64(), stats["timeouts"].as_u64()), (Some(1), Some(1)), "{stats}");
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn queues_past_the_isolate_call_slots() {
    let harness = std::sync::Arc::new(Harness::start(&["app"]).await);
    let app = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    harness.deploy("app", &app, json!({})).await;

    let requests: Vec<_> = (0..200)
        .map(|_| {
            let harness = std::sync::Arc::clone(&harness);
            tokio::spawn(async move { harness.get("app", "/sleep?20").await.status })
        })
        .collect();
    for request in requests {
        assert_eq!(request.await.unwrap(), StatusCode::OK);
    }

    // With no queue, calls past what the Isolate admits are refused at once.
    // libbeam reports Full at 64 calls or 1 MiB of reserved payload, and each
    // call reserves 64 KiB for its result, so that comes first.
    harness.deploy("app", &app, json!({"limits": {"maxQueued": 0, "requestTimeoutMs": 2000}})).await;
    let parked: Vec<_> = (0..64)
        .map(|_| {
            let harness = std::sync::Arc::clone(&harness);
            tokio::spawn(async move { harness.get("app", "/park").await.status })
        })
        .collect();
    let deadline = Instant::now() + Duration::from_secs(10);
    let in_flight = loop {
        let status = harness.worker_status("app").await;
        let (in_flight, overloaded) =
            (status["inFlight"].as_u64().unwrap(), status["stats"]["overloaded"].as_u64().unwrap());
        if in_flight + overloaded == 64 {
            break in_flight;
        }
        assert!(Instant::now() < deadline, "the parked calls never settled into slots: {status}");
        tokio::time::sleep(Duration::from_millis(10)).await;
    };
    assert!((1..64).contains(&in_flight), "{in_flight}");
    let refused = harness.get("app", "/").await;
    assert_eq!(refused.status, StatusCode::SERVICE_UNAVAILABLE);
    assert_eq!(refused.headers["retry-after"], "1");
    let mut timed_out = 0;
    for request in parked {
        match request.await.unwrap() {
            StatusCode::GATEWAY_TIMEOUT => timed_out += 1,
            status => assert_eq!(status, StatusCode::SERVICE_UNAVAILABLE),
        }
    }
    assert_eq!(timed_out, in_flight);
    match std::sync::Arc::try_unwrap(harness) {
        Ok(harness) => harness.stop().await,
        Err(_) => panic!("requests still hold the harness"),
    }
}

async fn get_until_ok(harness: &Harness, path: &str) -> Response {
    let deadline = Instant::now() + Duration::from_secs(10);
    loop {
        let response = harness.get("app", path).await;
        if response.status == StatusCode::OK {
            return response;
        }
        assert_eq!(response.status, StatusCode::SERVICE_UNAVAILABLE, "{}", response.text());
        assert!(Instant::now() < deadline, "the worker never came back");
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
}

#[tokio::test(flavor = "multi_thread")]
async fn keeps_serving_after_a_memory_limit() {
    let harness = Harness::start(&["app"]).await;
    let app = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    let deployed = harness.deploy("app", &app, json!({"limits": {"memoryMib": 32}})).await;
    assert_eq!(deployed.status, StatusCode::CREATED, "{}", deployed.text());

    // A call that exceeds the limit fails alone; the Isolate keeps serving.
    assert_eq!(harness.get("app", "/hog").await.status, StatusCode::BAD_GATEWAY);
    assert_eq!(harness.get("app", "/").await.text(), "v1");
    assert_eq!(harness.worker_status("app").await["stats"]["restarts"], 0);

    // A process that outlives its call and exceeds the limit closes the
    // Isolate; the runtime replaces it from the same modules.
    assert_eq!(harness.get("app", "/spawn-hog").await.status, StatusCode::OK);
    let deadline = Instant::now() + Duration::from_secs(10);
    while harness.worker_status("app").await["stats"]["restarts"] == 0 {
        assert_eq!(get_until_ok(&harness, "/").await.text(), "v1");
        assert!(Instant::now() < deadline, "the Isolate never restarted: {}", harness.worker_status("app").await);
    }
    assert_eq!(get_until_ok(&harness, "/").await.text(), "v1");
    assert_eq!(harness.worker_status("app").await["state"], "live");
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn virtual_time_moves_only_when_told() {
    let harness = Harness::start(&[]).await;
    let app = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    let clock = json!({"clock": {"mode": "virtual", "epochMs": 946_684_800_000u64}});
    assert_eq!(harness.deploy("clocked", &app, clock).await.status, StatusCode::CREATED);
    let now = || harness.control(Method::POST, "/v1/workers/clocked/call/demo/now", "");
    assert_eq!(now().await.text(), "946684800000");
    let advanced =
        harness.control(Method::POST, "/v1/workers/clocked/time", json!({"advanceMs": 1500}).to_string()).await;
    assert_eq!(advanced.status, StatusCode::OK, "{}", advanced.text());
    assert_eq!(now().await.text(), "946684801500");

    assert_eq!(harness.deploy("real", &app, json!({})).await.status, StatusCode::CREATED);
    let refused = harness.control(Method::POST, "/v1/workers/real/time", json!({"advanceMs": 1}).to_string()).await;
    assert_eq!(refused.status, StatusCode::CONFLICT);
    let echoed = harness.control(Method::POST, "/v1/workers/real/call/demo/echo", "bytes").await;
    assert_eq!(echoed.body, "bytes");
    let missing = harness.control(Method::POST, "/v1/workers/real/call/demo/absent", "").await;
    assert_eq!((missing.status, missing.json()["error"]["code"].clone()), (StatusCode::BAD_REQUEST, json!("rejected")));
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn raw_workers_take_bytes() {
    let harness = Harness::start(&["raw"]).await;
    let raw = artifact("raw", "raw.bytes.v1", &beams().raw);
    assert_eq!(harness.deploy("raw", &raw, json!({})).await.status, StatusCode::CREATED);
    let answer = harness.send(Method::POST, &harness.url("raw", "/"), &[], "abc").await;
    assert_eq!((answer.status, answer.body.as_ref()), (StatusCode::OK, &b"raw:abc"[..]));
    assert_eq!(answer.headers["content-type"], "application/octet-stream");
    assert_eq!(harness.get("raw", "/").await.status, StatusCode::METHOD_NOT_ALLOWED);
    harness.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn the_control_api_needs_its_token() {
    let harness = Harness::start(&[]).await;
    let url = format!("http://{}/v1/status", harness.runtime().control.as_ref().unwrap());
    assert_eq!(harness.send(Method::GET, &url, &[], "").await.status, StatusCode::UNAUTHORIZED);
    let wrong = harness.send(Method::GET, &url, &[("authorization", "Bearer nope")], "").await;
    assert_eq!(wrong.status, StatusCode::UNAUTHORIZED);
    let status = harness.control(Method::GET, "/v1/status", "").await;
    assert_eq!(status.status, StatusCode::OK);
    assert_eq!(status.json()["engineThreads"], 2);
    harness.stop().await;

    let refused = Runtime::start(ServeOptions {
        control: Some(ControlAddress::Tcp("127.0.0.1:0".into())),
        ..ServeOptions::default()
    })
    .await;
    assert!(refused.err().unwrap().to_string().contains("needs a token"));
}

#[cfg(unix)]
#[tokio::test(flavor = "multi_thread")]
async fn serves_control_on_a_unix_socket() {
    use std::os::unix::fs::PermissionsExt;
    // Unix socket paths are short (104 bytes on macOS), so not under target/.
    let path = std::env::temp_dir().join(format!("midgard-test-{}.sock", std::process::id()));
    let runtime = Runtime::start(ServeOptions {
        control: Some(ControlAddress::Unix(path.clone())),
        engine_threads: 1,
        ..ServeOptions::default()
    })
    .await
    .unwrap();
    assert_eq!(std::fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);

    let stream = tokio::net::UnixStream::connect(&path).await.unwrap();
    let (mut sender, connection) =
        hyper::client::conn::http1::handshake(hyper_util::rt::TokioIo::new(stream)).await.unwrap();
    tokio::spawn(connection);
    let request = Request::get("/v1/status").header("host", "midgard").body(Full::new(Bytes::new())).unwrap();
    let response = sender.send_request(request).await.unwrap();
    assert_eq!(response.status(), StatusCode::OK);

    let second =
        Runtime::start(ServeOptions { control: Some(ControlAddress::Unix(path.clone())), ..ServeOptions::default() })
            .await;
    assert!(second.err().unwrap().to_string().contains("another process"));
    runtime.shutdown().await;
    assert!(!path.exists(), "shutdown removes the socket file");
}

#[tokio::test(flavor = "multi_thread")]
async fn shutdown_finishes_in_flight_requests() {
    let harness = Harness::start(&["app"]).await;
    let app = artifact("demo", "midgard.bytes.v1", &beams().demo_v1);
    harness.deploy("app", &app, json!({})).await;
    let url = harness.url("app", "/sleep?300");
    let client = harness.client.clone();
    let request = tokio::spawn(async move {
        let request = Request::get(url).body(Full::new(Bytes::new())).unwrap();
        client.request(request).await.map(|response| response.status())
    });
    // Let the request reach the worker before shutting down.
    let deadline = Instant::now() + Duration::from_secs(10);
    while harness.worker_status("app").await["inFlight"] != 1 {
        assert!(Instant::now() < deadline);
        tokio::time::sleep(Duration::from_millis(5)).await;
    }
    harness.stop().await;
    assert_eq!(request.await.unwrap().unwrap(), StatusCode::OK);
}

#[tokio::test(flavor = "multi_thread")]
async fn startup_fails_on_a_broken_worker() {
    let dir = scratch();
    let config = dir.join("midgard.json");
    let broken = artifact("broken", "midgard.bytes.v1", &beams().broken);
    std::fs::write(
        &config,
        json!({"compatibilityDate": "2026-11-29", "workers": {"bad": {"artifact": broken}}}).to_string(),
    )
    .unwrap();
    let error = Runtime::start(ServeOptions { config: Some(config), ..ServeOptions::default() }).await.err().unwrap();
    assert!(error.to_string().starts_with("worker bad:"), "{error}");
}
