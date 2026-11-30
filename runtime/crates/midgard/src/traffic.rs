//! Traffic sockets: HTTP/1.1 in, one worker invocation per request.

use std::convert::Infallible;
use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

use bytes::Bytes;
use http::{HeaderValue, Method, Request, Response, StatusCode, header};
use http_body_util::{BodyExt, Full, Limited};
use hyper::body::Incoming;
use hyper::server::conn::http1;
use hyper::service::service_fn;
use hyper_util::rt::{TokioIo, TokioTimer};
use hyper_util::server::graceful::GracefulShutdown;
use tokio::net::TcpListener;
use tokio::sync::watch;
use tracing::{info, warn};

use crate::engine::{CallFailure, EngineHandle, Invocation, Target};
use crate::manifest::Protocol;
use crate::names::WorkerName;
use crate::protocol;

/// How long a client may take to send a request head.
const HEADER_READ_TIMEOUT: Duration = Duration::from_secs(10);
/// How long shutdown waits for open requests, which have their own deadlines.
pub const DRAIN_LIMIT: Duration = Duration::from_secs(30);

pub type Body = Full<Bytes>;

/// Request IDs: unique within a process, in every response and log line.
pub struct RequestIds(AtomicU64);

impl RequestIds {
    pub fn new() -> RequestIds {
        let seed = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_nanos() as u64);
        RequestIds(AtomicU64::new(seed.unwrap_or(1) << 16))
    }

    pub fn next(&self) -> u64 {
        self.0.fetch_add(1, Ordering::Relaxed)
    }
}

impl Default for RequestIds {
    fn default() -> Self {
        RequestIds::new()
    }
}

struct Socket {
    worker: WorkerName,
    engine: EngineHandle,
    ids: Arc<RequestIds>,
}

pub async fn serve(
    listener: TcpListener,
    worker: WorkerName,
    engine: EngineHandle,
    ids: Arc<RequestIds>,
    mut shutdown: watch::Receiver<bool>,
) {
    let socket = Arc::new(Socket { worker, engine, ids });
    let graceful = GracefulShutdown::new();
    loop {
        tokio::select! {
            accepted = listener.accept() => {
                let stream = match accepted {
                    Ok((stream, _peer)) => stream,
                    Err(error) => {
                        // Out of file descriptors and the like: back off, don't spin.
                        warn!(error = %error, "accept failed");
                        tokio::time::sleep(Duration::from_millis(50)).await;
                        continue;
                    }
                };
                let _ = stream.set_nodelay(true);
                let socket = Arc::clone(&socket);
                let service = service_fn(move |request| handle(Arc::clone(&socket), request));
                let connection = http1::Builder::new()
                    .timer(TokioTimer::new())
                    .header_read_timeout(HEADER_READ_TIMEOUT)
                    .serve_connection(TokioIo::new(stream), service);
                let connection = graceful.watch(connection);
                tokio::spawn(async move {
                    let _ = connection.await;
                });
            }
            _ = shutdown.changed() => break,
        }
    }
    drop(listener);
    let _ = tokio::time::timeout(DRAIN_LIMIT, graceful.shutdown()).await;
}

async fn handle(socket: Arc<Socket>, request: Request<Incoming>) -> Result<Response<Body>, Infallible> {
    let started = Instant::now();
    let request_id = socket.ids.next();
    let method = request.method().clone();
    let path = request.uri().path().to_owned();
    let mut response = respond(&socket, request, request_id).await;
    if let Ok(value) = HeaderValue::from_str(&format!("{request_id:016x}")) {
        response.headers_mut().insert("x-midgard-request-id", value);
    }
    info!(
        target: "midgard::access",
        worker = %socket.worker,
        request_id = format!("{request_id:016x}"),
        method = %method,
        path = %path,
        status = response.status().as_u16(),
        duration_ms = format!("{:.2}", started.elapsed().as_secs_f64() * 1000.0),
    );
    Ok(response)
}

fn text(status: StatusCode, message: impl Into<Bytes>) -> Response<Body> {
    let mut response = Response::new(Full::new(message.into()));
    *response.status_mut() = status;
    response.headers_mut().insert(header::CONTENT_TYPE, HeaderValue::from_static("text/plain; charset=utf-8"));
    response
}

enum BodyError {
    TooLarge,
    Read,
}

async fn read_body(body: Incoming, limit: usize) -> Result<Bytes, BodyError> {
    match Limited::new(body, limit).collect().await {
        Ok(collected) => Ok(collected.to_bytes()),
        Err(error) if error.downcast_ref::<http_body_util::LengthLimitError>().is_some() => Err(BodyError::TooLarge),
        Err(_) => Err(BodyError::Read),
    }
}

async fn respond(socket: &Socket, request: Request<Incoming>, request_id: u64) -> Response<Body> {
    let Some(protocol) = socket.engine.protocol(&socket.worker) else {
        return text(StatusCode::SERVICE_UNAVAILABLE, "no version of this worker is deployed\n");
    };
    match protocol {
        Protocol::MidgardBytesV1 => midgard_bytes(socket, request, request_id).await,
        Protocol::RawBytesV1 => raw_bytes(socket, request, request_id).await,
    }
}

async fn midgard_bytes(socket: &Socket, request: Request<Incoming>, request_id: u64) -> Response<Body> {
    let (parts, body) = request.into_parts();
    let body = match read_body(body, protocol::MAX_BODY).await {
        Ok(body) => body,
        Err(BodyError::TooLarge) => return text(StatusCode::PAYLOAD_TOO_LARGE, "the request body exceeds 32 KiB\n"),
        Err(BodyError::Read) => return text(StatusCode::BAD_REQUEST, "cannot read the request body\n"),
    };
    let headers: Vec<(&str, &[u8])> =
        parts.headers.iter().map(|(name, value)| (name.as_str(), value.as_bytes())).collect();
    let frame = protocol::encode_request(&protocol::Request {
        method: parts.method.as_str(),
        path: parts.uri.path(),
        query: parts.uri.query().unwrap_or(""),
        headers,
        body: &body,
    });
    let frame = match frame {
        Ok(frame) => frame,
        Err(error) => {
            return text(
                StatusCode::BAD_REQUEST,
                format!("the request exceeds the worker protocol's limits: {error}\n"),
            );
        }
    };
    let reply = match invoke(socket, Protocol::MidgardBytesV1, frame, request_id).await {
        Ok(reply) => reply,
        Err(failure) => return failure_response(failure),
    };
    match protocol::decode_response(&reply) {
        Ok((status, body)) if status >= 200 => {
            let status = StatusCode::from_u16(status).unwrap_or(StatusCode::BAD_GATEWAY);
            text(status, Bytes::copy_from_slice(body))
        }
        _ => {
            warn!(worker = %socket.worker, request_id = format!("{request_id:016x}"),
                  "the worker returned something other than a midgard.bytes.v1 response frame");
            text(StatusCode::BAD_GATEWAY, "the worker returned an invalid response\n")
        }
    }
}

async fn raw_bytes(socket: &Socket, request: Request<Incoming>, request_id: u64) -> Response<Body> {
    if request.method() != Method::POST {
        let mut response = text(StatusCode::METHOD_NOT_ALLOWED, "POST the input bytes\n");
        response.headers_mut().insert(header::ALLOW, HeaderValue::from_static("POST"));
        return response;
    }
    let body = match read_body(request.into_body(), protocol::MAX_FRAME).await {
        Ok(body) => body,
        Err(BodyError::TooLarge) => return text(StatusCode::PAYLOAD_TOO_LARGE, "the request body exceeds 64 KiB\n"),
        Err(BodyError::Read) => return text(StatusCode::BAD_REQUEST, "cannot read the request body\n"),
    };
    match invoke(socket, Protocol::RawBytesV1, body.to_vec(), request_id).await {
        Ok(reply) => {
            let mut response = Response::new(Full::new(Bytes::from(reply)));
            response.headers_mut().insert(header::CONTENT_TYPE, HeaderValue::from_static("application/octet-stream"));
            response
        }
        Err(failure) => failure_response(failure),
    }
}

async fn invoke(socket: &Socket, protocol: Protocol, input: Vec<u8>, request_id: u64) -> Result<Vec<u8>, CallFailure> {
    let invocation = Invocation {
        worker: socket.worker.clone(),
        target: Target::Entrypoint(protocol),
        input,
        timeout: None,
        request_id,
    };
    socket.engine.invoke(invocation).await
}

/// Error responses name the failure, never libbeam's diagnostic: that goes to
/// the log, under the same request ID.
fn failure_response(failure: CallFailure) -> Response<Body> {
    let retry = |mut response: Response<Body>| {
        response.headers_mut().insert(header::RETRY_AFTER, HeaderValue::from_static("1"));
        response
    };
    match failure {
        CallFailure::NotDeployed => text(StatusCode::SERVICE_UNAVAILABLE, "no version of this worker is deployed\n"),
        CallFailure::Overloaded => retry(text(StatusCode::SERVICE_UNAVAILABLE, "the worker is overloaded\n")),
        CallFailure::Restarting => retry(text(StatusCode::SERVICE_UNAVAILABLE, "the worker is restarting\n")),
        CallFailure::ProtocolChanged => {
            retry(text(StatusCode::SERVICE_UNAVAILABLE, "the worker is being redeployed\n"))
        }
        CallFailure::ShuttingDown => {
            let mut response = text(StatusCode::SERVICE_UNAVAILABLE, "the runtime is shutting down\n");
            response.headers_mut().insert(header::CONNECTION, HeaderValue::from_static("close"));
            response
        }
        CallFailure::Timeout => text(StatusCode::GATEWAY_TIMEOUT, "the worker didn't answer in time\n"),
        CallFailure::Crashed(_) => text(StatusCode::BAD_GATEWAY, "the worker raised an exception\n"),
        CallFailure::WorkLimit(_) => text(StatusCode::BAD_GATEWAY, "the worker exceeded its work limit\n"),
        CallFailure::MemoryLimit(_) => text(StatusCode::BAD_GATEWAY, "the worker exceeded its memory limit\n"),
        CallFailure::Rejected(_) => text(StatusCode::BAD_REQUEST, "the runtime refused the request\n"),
        CallFailure::Internal(_) => text(StatusCode::INTERNAL_SERVER_ERROR, "internal error\n"),
    }
}
