//! The control API (RFD0006): HTTP/1.1 + JSON on its own listener, a Unix
//! socket or TCP with a bearer token. It is the only way to change what runs.

use std::convert::Infallible;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

use bytes::Bytes;
use http::{HeaderValue, Method, Request, Response, StatusCode, header};
use http_body_util::{BodyExt, Full, Limited};
use hyper::body::Incoming;
use hyper::server::conn::http1;
use hyper::service::service_fn;
use hyper_util::rt::{TokioIo, TokioTimer};
use hyper_util::server::graceful::GracefulShutdown;
use serde::Deserialize;
use serde_json::{Value, json};
use tokio::io::{AsyncRead, AsyncWrite};
use tokio::net::TcpListener;
use tokio::sync::watch;
use tracing::{info, warn};

use crate::config::{COMPATIBILITY_DATE, Clock, Limits, WorkerSettings};
use crate::engine::{CallFailure, DeployError, DeployPlan, DeployResult, EngineHandle, Invocation, Target, TimeError};
use crate::manifest::{MAX_MODULE_BYTES, Manifest};
use crate::names::{FunctionName, ModuleName, Sha256, WorkerName};
use crate::protocol::MAX_FRAME;
use crate::store::{ModuleStore, Stored};
use crate::traffic::{Body, DRAIN_LIMIT, RequestIds};

const MAX_JSON_BODY: usize = 1 << 20;
const MAX_CALL_TIMEOUT_MS: u64 = 3_600_000;

pub struct Control {
    pub engine: EngineHandle,
    pub store: Arc<ModuleStore>,
    /// SHA-256 of the bearer token, when one is required.
    pub token: Option<Sha256>,
    pub started: Instant,
    pub engine_threads: u32,
    pub ids: Arc<RequestIds>,
}

pub enum ControlListener {
    Tcp(TcpListener),
    #[cfg(unix)]
    Unix(tokio::net::UnixListener, PathBuf),
}

pub async fn serve(listener: ControlListener, control: Arc<Control>, mut shutdown: watch::Receiver<bool>) {
    let graceful = GracefulShutdown::new();
    loop {
        tokio::select! {
            accepted = accept(&listener, &control, &graceful) => {
                if let Err(error) = accepted {
                    warn!(error = %error, "control accept failed");
                    tokio::time::sleep(Duration::from_millis(50)).await;
                }
            }
            _ = shutdown.changed() => break,
        }
    }
    #[cfg(unix)]
    if let ControlListener::Unix(_, path) = &listener {
        let _ = std::fs::remove_file(path);
    }
    drop(listener);
    let _ = tokio::time::timeout(DRAIN_LIMIT, graceful.shutdown()).await;
}

async fn accept(listener: &ControlListener, control: &Arc<Control>, graceful: &GracefulShutdown) -> std::io::Result<()> {
    match listener {
        ControlListener::Tcp(listener) => {
            let (stream, _) = listener.accept().await?;
            let _ = stream.set_nodelay(true);
            spawn_connection(stream, control, graceful);
        }
        #[cfg(unix)]
        ControlListener::Unix(listener, _) => {
            let (stream, _) = listener.accept().await?;
            spawn_connection(stream, control, graceful);
        }
    }
    Ok(())
}

fn spawn_connection<IO>(io: IO, control: &Arc<Control>, graceful: &GracefulShutdown)
where
    IO: AsyncRead + AsyncWrite + Unpin + Send + 'static,
{
    let control = Arc::clone(control);
    let service = service_fn(move |request| handle(Arc::clone(&control), request));
    let connection = http1::Builder::new()
        .timer(TokioTimer::new())
        .header_read_timeout(Duration::from_secs(10))
        .serve_connection(TokioIo::new(io), service);
    let connection = graceful.watch(connection);
    tokio::spawn(async move {
        let _ = connection.await;
    });
}

fn json_response(status: StatusCode, value: Value) -> Response<Body> {
    let mut body = serde_json::to_vec(&value).unwrap_or_default();
    body.push(b'\n');
    let mut response = Response::new(Full::new(Bytes::from(body)));
    *response.status_mut() = status;
    response.headers_mut().insert(header::CONTENT_TYPE, HeaderValue::from_static("application/json"));
    response
}

fn error(status: StatusCode, code: &str, message: impl std::fmt::Display) -> Response<Body> {
    json_response(status, json!({"error": {"code": code, "message": message.to_string()}}))
}

/// Compares in constant time, on digests so lengths don't leak either.
fn authorized(control: &Control, request: &Request<Incoming>) -> bool {
    let Some(expected) = control.token else { return true };
    let supplied = request
        .headers()
        .get(header::AUTHORIZATION)
        .and_then(|value| value.to_str().ok())
        .and_then(|value| value.strip_prefix("Bearer "));
    let Some(supplied) = supplied else { return false };
    let supplied = Sha256::of(supplied.as_bytes()).to_string();
    let expected = expected.to_string();
    supplied.bytes().zip(expected.bytes()).fold(0u8, |acc, (a, b)| acc | (a ^ b)) == 0
}

/// The body, or the error response to send instead.
async fn read_body(body: Incoming, limit: usize) -> Result<Bytes, Box<Response<Body>>> {
    match Limited::new(body, limit).collect().await {
        Ok(collected) => Ok(collected.to_bytes()),
        Err(failure) if failure.downcast_ref::<http_body_util::LengthLimitError>().is_some() => {
            Err(Box::new(error(StatusCode::PAYLOAD_TOO_LARGE, "too_large", format!("the body exceeds {limit} bytes"))))
        }
        Err(failure) => Err(Box::new(error(StatusCode::BAD_REQUEST, "bad_body", failure))),
    }
}

async fn handle(control: Arc<Control>, request: Request<Incoming>) -> Result<Response<Body>, Infallible> {
    if !authorized(&control, &request) {
        let mut response = error(StatusCode::UNAUTHORIZED, "unauthorized", "send Authorization: Bearer <token>");
        response.headers_mut().insert(header::WWW_AUTHENTICATE, HeaderValue::from_static("Bearer"));
        return Ok(response);
    }
    let method = request.method().clone();
    let path = request.uri().path().to_owned();
    let response = route(&control, request).await;
    info!(target: "midgard::control", method = %method, path = %path, status = response.status().as_u16());
    Ok(response)
}

async fn route(control: &Control, request: Request<Incoming>) -> Response<Body> {
    let path = request.uri().path().to_owned();
    let segments: Vec<&str> = path.trim_matches('/').split('/').collect();
    let method = request.method().clone();
    match (method, segments.as_slice()) {
        (Method::GET, ["v1", "status"]) => status(control).await,
        (Method::GET, ["v1", "workers"]) => {
            json_response(StatusCode::OK, json!({"workers": control.engine.status().await}))
        }
        (Method::GET, ["v1", "workers", name]) => with_worker(name, |name| worker_status(control, name)).await,
        (Method::PUT, ["v1", "workers", name]) => {
            let name = match name.parse::<WorkerName>() {
                Ok(name) => name,
                Err(failure) => return error(StatusCode::BAD_REQUEST, "invalid_name", failure),
            };
            deploy(control, name, request).await
        }
        (Method::DELETE, ["v1", "workers", name]) => with_worker(name, |name| remove(control, name)).await,
        (Method::PUT, ["v1", "modules", sha256]) => upload(control, sha256, request).await,
        (Method::POST, ["v1", "workers", name, "call", module, function]) => {
            let target = (name.parse::<WorkerName>(), module.parse::<ModuleName>(), function.parse::<FunctionName>());
            match target {
                (Ok(name), Ok(module), Ok(function)) => call(control, name, module, function, request).await,
                (Err(failure), _, _) => error(StatusCode::BAD_REQUEST, "invalid_name", failure),
                (_, Err(failure), _) | (_, _, Err(failure)) => error(StatusCode::BAD_REQUEST, "invalid_name", failure),
            }
        }
        (Method::POST, ["v1", "workers", name, "time"]) => {
            let name = match name.parse::<WorkerName>() {
                Ok(name) => name,
                Err(failure) => return error(StatusCode::BAD_REQUEST, "invalid_name", failure),
            };
            advance_time(control, name, request).await
        }
        (_, ["v1", "status" | "workers"] | ["v1", "workers", _] | ["v1", "modules", _]) => {
            error(StatusCode::METHOD_NOT_ALLOWED, "method_not_allowed", "this resource doesn't take that method")
        }
        _ => error(StatusCode::NOT_FOUND, "not_found", "no such control API resource; see RFD0006"),
    }
}

async fn with_worker<F, Fut>(name: &str, then: F) -> Response<Body>
where
    F: FnOnce(WorkerName) -> Fut,
    Fut: std::future::Future<Output = Response<Body>>,
{
    match name.parse::<WorkerName>() {
        Ok(name) => then(name).await,
        Err(failure) => error(StatusCode::BAD_REQUEST, "invalid_name", failure),
    }
}

async fn status(control: &Control) -> Response<Body> {
    let workers = control.engine.status().await;
    let (modules, bytes) = control.store.usage();
    json_response(
        StatusCode::OK,
        json!({
            "midgard": env!("CARGO_PKG_VERSION"),
            "compatibilityDate": COMPATIBILITY_DATE,
            "libbeamCApiVersion": libbeam::C_API_VERSION,
            "uptimeMs": control.started.elapsed().as_millis() as u64,
            "engineThreads": control.engine_threads,
            "workers": workers.len(),
            "modules": {"count": modules, "bytes": bytes},
        }),
    )
}

async fn worker_status(control: &Control, name: WorkerName) -> Response<Body> {
    match control.engine.status().await.into_iter().find(|worker| worker.name == name) {
        Some(worker) => json_response(StatusCode::OK, json!(worker)),
        None => error(StatusCode::NOT_FOUND, "not_deployed", format!("no worker named {name}")),
    }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
struct DeployRequest {
    manifest: Value,
    #[serde(default)]
    limits: Limits,
    #[serde(default)]
    clock: Clock,
}

async fn deploy(control: &Control, name: WorkerName, request: Request<Incoming>) -> Response<Body> {
    let body = match read_body(request.into_body(), MAX_JSON_BODY).await {
        Ok(body) => body,
        Err(response) => return *response,
    };
    let deploy: DeployRequest = match serde_json::from_slice(&body) {
        Ok(deploy) => deploy,
        Err(failure) => return error(StatusCode::BAD_REQUEST, "invalid_request", failure),
    };
    if let Err(failure) = deploy.limits.check() {
        return error(StatusCode::UNPROCESSABLE_ENTITY, "invalid_limits", failure);
    }
    let manifest = match Manifest::from_value(deploy.manifest) {
        Ok(manifest) => manifest,
        Err(failure) => return error(StatusCode::UNPROCESSABLE_ENTITY, "invalid_manifest", failure),
    };
    let modules = match control.store.resolve(&manifest) {
        Ok(modules) => modules,
        Err(missing) => {
            let message = format!("upload {} module(s) with PUT /v1/modules/{{sha256}}, then retry", missing.len());
            return json_response(
                StatusCode::CONFLICT,
                json!({"error": {"code": "missing_modules", "message": message, "missing": missing}}),
            );
        }
    };
    let settings = WorkerSettings { limits: deploy.limits, clock: deploy.clock };
    let plan = DeployPlan { version: manifest.version(), manifest, modules, settings };
    match control.engine.deploy(name.clone(), plan).await {
        Ok(report) => {
            let status = if report.result == DeployResult::Created { StatusCode::CREATED } else { StatusCode::OK };
            let mut body = json!(report);
            body["worker"] = json!(name);
            json_response(status, body)
        }
        Err(failure @ (DeployError::Isolate(_) | DeployError::Load(_))) => {
            error(StatusCode::UNPROCESSABLE_ENTITY, "load_failed", failure)
        }
        Err(failure @ DeployError::Probe(_)) => error(StatusCode::UNPROCESSABLE_ENTITY, "probe_failed", failure),
        Err(failure @ DeployError::Removed) => error(StatusCode::CONFLICT, "removed", failure),
        Err(failure @ DeployError::ShuttingDown) => error(StatusCode::SERVICE_UNAVAILABLE, "shutting_down", failure),
        Err(failure @ DeployError::EngineGone) => error(StatusCode::INTERNAL_SERVER_ERROR, "internal", failure),
    }
}

async fn remove(control: &Control, name: WorkerName) -> Response<Body> {
    if control.engine.remove(name.clone()).await {
        let mut response = Response::new(Full::new(Bytes::new()));
        *response.status_mut() = StatusCode::NO_CONTENT;
        response
    } else {
        error(StatusCode::NOT_FOUND, "not_deployed", format!("no worker named {name}"))
    }
}

async fn upload(control: &Control, sha256: &str, request: Request<Incoming>) -> Response<Body> {
    let expected = match sha256.parse::<Sha256>() {
        Ok(expected) => expected,
        Err(failure) => return error(StatusCode::BAD_REQUEST, "invalid_sha256", failure),
    };
    let body = match read_body(request.into_body(), MAX_MODULE_BYTES).await {
        Ok(body) => body,
        Err(response) => return *response,
    };
    match control.store.put(expected, body.to_vec()) {
        Ok(Stored::New) => json_response(StatusCode::CREATED, json!({"sha256": expected, "size": body.len()})),
        Ok(Stored::Existing) => json_response(StatusCode::OK, json!({"sha256": expected, "size": body.len()})),
        Err(failure) => error(StatusCode::BAD_REQUEST, "invalid_module", failure),
    }
}

fn query_timeout(request: &Request<Incoming>) -> Result<Option<Duration>, String> {
    let Some(query) = request.uri().query() else { return Ok(None) };
    let mut timeout = None;
    for pair in query.split('&').filter(|pair| !pair.is_empty()) {
        match pair.split_once('=') {
            Some(("timeoutMs", value)) => match value.parse::<u64>() {
                Ok(ms) if (1..=MAX_CALL_TIMEOUT_MS).contains(&ms) => timeout = Some(Duration::from_millis(ms)),
                _ => return Err(format!("timeoutMs must be 1 to {MAX_CALL_TIMEOUT_MS}")),
            },
            _ => return Err(format!("unknown query parameter {pair:?}; only timeoutMs is accepted")),
        }
    }
    Ok(timeout)
}

async fn call(
    control: &Control,
    name: WorkerName,
    module: ModuleName,
    function: FunctionName,
    request: Request<Incoming>,
) -> Response<Body> {
    let timeout = match query_timeout(&request) {
        Ok(timeout) => timeout,
        Err(failure) => return error(StatusCode::BAD_REQUEST, "invalid_request", failure),
    };
    let input = match read_body(request.into_body(), MAX_FRAME).await {
        Ok(input) => input,
        Err(response) => return *response,
    };
    let invocation = Invocation {
        worker: name,
        target: Target::Function { module, function },
        input: input.to_vec(),
        timeout,
        request_id: control.ids.next(),
    };
    match control.engine.invoke(invocation).await {
        Ok(output) => {
            let mut response = Response::new(Full::new(Bytes::from(output)));
            response
                .headers_mut()
                .insert(header::CONTENT_TYPE, HeaderValue::from_static("application/octet-stream"));
            response
        }
        Err(failure) => call_failure(failure),
    }
}

/// The control API is trusted, so failures carry libbeam's diagnostic.
fn call_failure(failure: CallFailure) -> Response<Body> {
    let (status, code) = match &failure {
        CallFailure::NotDeployed => (StatusCode::NOT_FOUND, "not_deployed"),
        CallFailure::Overloaded => (StatusCode::SERVICE_UNAVAILABLE, "overloaded"),
        CallFailure::Restarting => (StatusCode::SERVICE_UNAVAILABLE, "restarting"),
        CallFailure::ShuttingDown => (StatusCode::SERVICE_UNAVAILABLE, "shutting_down"),
        CallFailure::ProtocolChanged => (StatusCode::SERVICE_UNAVAILABLE, "redeploying"),
        CallFailure::Timeout => (StatusCode::GATEWAY_TIMEOUT, "timeout"),
        CallFailure::Crashed(_) => (StatusCode::BAD_GATEWAY, "exception"),
        CallFailure::WorkLimit(_) => (StatusCode::BAD_GATEWAY, "work_limit"),
        CallFailure::MemoryLimit(_) => (StatusCode::BAD_GATEWAY, "memory_limit"),
        CallFailure::Rejected(_) => (StatusCode::BAD_REQUEST, "rejected"),
        CallFailure::Internal(_) => (StatusCode::INTERNAL_SERVER_ERROR, "internal"),
    };
    error(status, code, failure)
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
struct AdvanceTime {
    advance_ms: u64,
}

async fn advance_time(control: &Control, name: WorkerName, request: Request<Incoming>) -> Response<Body> {
    let body = match read_body(request.into_body(), MAX_JSON_BODY).await {
        Ok(body) => body,
        Err(response) => return *response,
    };
    let advance: AdvanceTime = match serde_json::from_slice(&body) {
        Ok(advance) => advance,
        Err(failure) => return error(StatusCode::BAD_REQUEST, "invalid_request", failure),
    };
    match control.engine.advance_time(name, advance.advance_ms).await {
        Ok(()) => json_response(StatusCode::OK, json!({"advancedMs": advance.advance_ms})),
        Err(failure @ TimeError::NotDeployed) => error(StatusCode::NOT_FOUND, "not_deployed", failure),
        Err(failure @ TimeError::Refused(_)) => error(StatusCode::CONFLICT, "invalid_state", failure),
        Err(failure @ TimeError::EngineGone) => error(StatusCode::INTERNAL_SERVER_ERROR, "internal", failure),
    }
}
