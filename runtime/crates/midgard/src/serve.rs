//! Puts a runtime together: the Engine thread, the config's deploys, traffic
//! sockets and the control listener, and takes it apart again in order.

use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::str::FromStr;
use std::sync::Arc;
use std::time::Instant;

use serde_json::json;
use tokio::net::TcpListener;
use tokio::sync::watch;
use tokio::task::JoinHandle;
use tracing::info;

use crate::artifact::{self, ArtifactError};
use crate::config::{self, Config, ConfigError, SocketConfig, WorkerConfig};
use crate::control::{self, Control, ControlListener};
use crate::engine::{DeployError, DeployPlan, DeployReport, EngineConfig, EngineHandle};
use crate::names::{Sha256, WorkerName};
use crate::store::ModuleStore;
use crate::traffic::{self, RequestIds};

/// Bearer tokens shorter than this are refused.
pub const MIN_TOKEN_BYTES: usize = 32;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ControlAddress {
    Tcp(String),
    Unix(PathBuf),
}

impl FromStr for ControlAddress {
    type Err = String;
    fn from_str(value: &str) -> Result<Self, String> {
        match value.strip_prefix("unix:") {
            Some("") => Err("unix: needs a socket path, as in unix:/tmp/midgard.sock".into()),
            Some(path) => Ok(ControlAddress::Unix(PathBuf::from(path))),
            None => config::check_address(value).map(|()| ControlAddress::Tcp(value.to_owned())),
        }
    }
}

#[derive(Debug, Clone)]
pub struct ServeOptions {
    /// A `midgard.json` to deploy before serving.
    pub config: Option<PathBuf>,
    /// Sockets beyond the config's.
    pub listen: Vec<SocketConfig>,
    pub control: Option<ControlAddress>,
    pub control_token: Option<String>,
    pub engine_threads: u32,
    pub module_cache_bytes: usize,
}

impl Default for ServeOptions {
    fn default() -> Self {
        ServeOptions {
            config: None,
            listen: Vec::new(),
            control: None,
            control_token: None,
            engine_threads: 0,
            module_cache_bytes: 1 << 30,
        }
    }
}

#[derive(Debug, thiserror::Error)]
pub enum ServeError {
    #[error(transparent)]
    Config(#[from] ConfigError),
    #[error("worker {worker}: {source}")]
    Artifact { worker: WorkerName, source: ArtifactError },
    #[error("worker {worker}: {source}")]
    Deploy { worker: WorkerName, source: DeployError },
    #[error("cannot start libbeam: {0}")]
    Engine(libbeam::Error),
    #[error("cannot listen on {address}: {source}")]
    Listen { address: String, source: std::io::Error },
    #[error("{0}")]
    Invalid(String),
}

#[derive(Debug, Clone)]
pub struct BoundSocket {
    pub address: SocketAddr,
    pub worker: WorkerName,
}

pub struct Runtime {
    pub engine: EngineHandle,
    pub store: Arc<ModuleStore>,
    pub sockets: Vec<BoundSocket>,
    /// `unix:/path` or `host:port`, as bound.
    pub control: Option<String>,
    shutdown: watch::Sender<bool>,
    tasks: Vec<JoinHandle<()>>,
    engine_thread: Option<std::thread::JoinHandle<()>>,
}

/// Reads an artifact off the async threads and stores its modules.
pub async fn load_artifact(store: &ModuleStore, worker: &WorkerConfig) -> Result<DeployPlan, ServeError> {
    let path = worker.artifact.clone();
    let artifact = tokio::task::spawn_blocking(move || artifact::read(&path))
        .await
        .map_err(|error| ServeError::Invalid(format!("artifact reader panicked: {error}")))?
        .map_err(|source| ServeError::Artifact { worker: worker.name.clone(), source })?;
    for (record, bytes) in artifact.manifest.modules.iter().zip(&artifact.modules) {
        store.insert(record.sha256, Arc::clone(bytes));
    }
    Ok(DeployPlan {
        version: artifact.manifest.version(),
        manifest: artifact.manifest,
        modules: artifact.modules,
        settings: worker.settings,
    })
}

async fn deploy_all(engine: &EngineHandle, store: &ModuleStore, config: &Config) -> Result<(), ServeError> {
    for worker in &config.workers {
        let plan = load_artifact(store, worker).await?;
        engine
            .deploy(worker.name.clone(), plan)
            .await
            .map_err(|source| ServeError::Deploy { worker: worker.name.clone(), source })?;
    }
    Ok(())
}

#[cfg(unix)]
fn bind_unix(path: &Path) -> std::io::Result<tokio::net::UnixListener> {
    use std::os::unix::fs::PermissionsExt;
    if std::fs::symlink_metadata(path).is_ok() {
        // A live runtime answers on its socket; a stale file doesn't.
        if std::os::unix::net::UnixStream::connect(path).is_ok() {
            return Err(std::io::Error::new(std::io::ErrorKind::AddrInUse, "another process is listening there"));
        }
        std::fs::remove_file(path)?;
    }
    let listener = tokio::net::UnixListener::bind(path)?;
    std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o600))?;
    Ok(listener)
}

async fn bind_control(address: &ControlAddress) -> Result<(ControlListener, String), ServeError> {
    let listen_error = |source| ServeError::Listen { address: format!("{address:?}"), source };
    match address {
        ControlAddress::Tcp(address) => {
            let listener = TcpListener::bind(address)
                .await
                .map_err(|source| ServeError::Listen { address: address.clone(), source })?;
            let bound = listener.local_addr().map_err(listen_error)?.to_string();
            Ok((ControlListener::Tcp(listener), bound))
        }
        #[cfg(unix)]
        ControlAddress::Unix(path) => {
            let listener = bind_unix(path)
                .map_err(|source| ServeError::Listen { address: format!("unix:{}", path.display()), source })?;
            Ok((ControlListener::Unix(listener, path.clone()), format!("unix:{}", path.display())))
        }
        #[cfg(not(unix))]
        ControlAddress::Unix(_) => Err(ServeError::Invalid("unix sockets need a Unix host; use host:port".into())),
    }
}

impl Runtime {
    pub async fn start(options: ServeOptions) -> Result<Runtime, ServeError> {
        let token = match (&options.control, &options.control_token) {
            (_, Some(token)) if token.len() < MIN_TOKEN_BYTES => {
                return Err(ServeError::Invalid(format!("the control token must be at least {MIN_TOKEN_BYTES} bytes")));
            }
            (Some(ControlAddress::Tcp(address)), None) => {
                return Err(ServeError::Invalid(format!(
                    "a TCP control listener ({address}) needs a token: set MIDGARD_CONTROL_TOKEN or pass --control-token-file"
                )));
            }
            (_, token) => token.as_deref().map(|token| Sha256::of(token.as_bytes())),
        };
        let config = match &options.config {
            Some(path) => Some(Config::load(path)?),
            None => None,
        };
        let mut sockets: Vec<SocketConfig> = config.iter().flat_map(|c| c.sockets.clone()).collect();
        for socket in &options.listen {
            if sockets.iter().any(|s| config::same_address(&s.address, &socket.address)) {
                return Err(ServeError::Invalid(format!("socket address {} is listed twice", socket.address)));
            }
            sockets.push(socket.clone());
        }

        let (engine, engine_thread) =
            EngineHandle::start(EngineConfig { worker_threads: options.engine_threads }).map_err(ServeError::Engine)?;
        let store = Arc::new(ModuleStore::new(options.module_cache_bytes));
        let mut runtime = Runtime {
            engine: engine.clone(),
            store: Arc::clone(&store),
            sockets: Vec::new(),
            control: None,
            shutdown: watch::channel(false).0,
            tasks: Vec::new(),
            engine_thread: Some(engine_thread),
        };
        if let Err(error) = runtime.open(config.as_ref(), &sockets, options.control.as_ref(), token, &options).await {
            runtime.shutdown().await;
            return Err(error);
        }
        Ok(runtime)
    }

    /// Deploys before listening, so a socket never serves half a config.
    async fn open(
        &mut self,
        config: Option<&Config>,
        sockets: &[SocketConfig],
        control: Option<&ControlAddress>,
        token: Option<Sha256>,
        options: &ServeOptions,
    ) -> Result<(), ServeError> {
        if let Some(config) = config {
            deploy_all(&self.engine, &self.store, config).await?;
        }
        let ids = Arc::new(RequestIds::new());
        let mut listeners = Vec::with_capacity(sockets.len());
        for socket in sockets {
            let listener = TcpListener::bind(&socket.address)
                .await
                .map_err(|source| ServeError::Listen { address: socket.address.clone(), source })?;
            let address = listener
                .local_addr()
                .map_err(|source| ServeError::Listen { address: socket.address.clone(), source })?;
            listeners.push((listener, socket.worker.clone()));
            self.sockets.push(BoundSocket { address, worker: socket.worker.clone() });
        }
        let control_listener = match control {
            Some(address) => {
                let (listener, bound) = bind_control(address).await?;
                self.control = Some(bound);
                Some(listener)
            }
            None => None,
        };
        for ((listener, worker), bound) in listeners.into_iter().zip(&self.sockets) {
            info!(address = %bound.address, worker = %worker, "listening");
            let task =
                traffic::serve(listener, worker, self.engine.clone(), Arc::clone(&ids), self.shutdown.subscribe());
            self.tasks.push(tokio::spawn(task));
        }
        if let Some(listener) = control_listener {
            info!(address = self.control.as_deref().unwrap_or(""), "control API listening");
            let control = Arc::new(Control {
                engine: self.engine.clone(),
                store: Arc::clone(&self.store),
                token,
                started: Instant::now(),
                engine_threads: resolved_threads(options.engine_threads),
                ids,
            });
            self.tasks.push(tokio::spawn(control::serve(listener, control, self.shutdown.subscribe())));
        }
        Ok(())
    }

    /// One JSON line for tools: what is listening where.
    pub fn ready_line(&self) -> String {
        let sockets: Vec<_> =
            self.sockets.iter().map(|s| json!({"address": s.address.to_string(), "worker": s.worker})).collect();
        json!({"ready": true, "midgard": env!("CARGO_PKG_VERSION"), "control": self.control, "sockets": sockets})
            .to_string()
    }

    /// Stops accepting, lets open requests finish, then reclaims every
    /// Isolate and stops the Engine.
    pub async fn shutdown(mut self) {
        let _ = self.shutdown.send(true);
        for task in self.tasks.drain(..) {
            let _ = task.await;
        }
        self.engine.shutdown().await;
        if let Some(thread) = self.engine_thread.take() {
            let _ = tokio::task::spawn_blocking(move || thread.join()).await;
        }
    }
}

/// libbeam's worker count: one per online CPU (at most 256) when 0.
fn resolved_threads(requested: u32) -> u32 {
    match requested {
        0 => std::thread::available_parallelism().map_or(1, |n| n.get().min(256) as u32),
        n => n,
    }
}

/// One worker's `midgard check` result.
pub struct Checked {
    pub worker: WorkerName,
    pub modules: usize,
    pub bytes: usize,
    pub outcome: Result<DeployReport, String>,
}

/// Everything `serve` does with a config short of listening: verify every
/// artifact, load each worker into a throwaway Engine and probe it.
pub async fn check(path: &Path, engine_threads: u32) -> Result<Vec<Checked>, ServeError> {
    let config = Config::load(path)?;
    check_workers(&config.workers, engine_threads).await
}

/// Loads each worker into a throwaway Engine and probes it, as `check` does.
pub async fn check_workers(workers: &[WorkerConfig], engine_threads: u32) -> Result<Vec<Checked>, ServeError> {
    let (engine, thread) =
        EngineHandle::start(EngineConfig { worker_threads: engine_threads }).map_err(ServeError::Engine)?;
    let store = ModuleStore::new(usize::MAX);
    let mut results = Vec::with_capacity(workers.len());
    for worker in workers {
        let checked = match load_artifact(&store, worker).await {
            Err(error) => {
                Checked { worker: worker.name.clone(), modules: 0, bytes: 0, outcome: Err(error.to_string()) }
            }
            Ok(plan) => {
                let (modules, bytes) = (plan.manifest.modules.len(), plan.manifest.total_bytes());
                let outcome = engine.deploy(worker.name.clone(), plan).await.map_err(|error| error.to_string());
                Checked { worker: worker.name.clone(), modules, bytes, outcome }
            }
        };
        results.push(checked);
    }
    engine.shutdown().await;
    let _ = tokio::task::spawn_blocking(move || thread.join()).await;
    Ok(results)
}

/// `ADDRESS=WORKER`, as `--listen` takes it.
pub fn parse_listen(value: &str) -> Result<SocketConfig, String> {
    let (address, worker) = value
        .rsplit_once('=')
        .ok_or_else(|| format!("--listen {value:?} must be ADDRESS=WORKER, as in 127.0.0.1:8080=app"))?;
    config::check_address(address)?;
    let worker = worker.parse::<WorkerName>().map_err(|error| error.to_string())?;
    Ok(SocketConfig { address: address.to_owned(), worker })
}
