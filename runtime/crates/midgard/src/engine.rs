//! The Engine thread: the one thread that calls libbeam (RFD0006).
//!
//! It owns the Engine, every Isolate and call, and the deployments table. The
//! rest of the process talks to it through an [`EngineHandle`]: commands go in
//! over a channel and answers come back on oneshot channels. The thread sleeps
//! in `park_timeout` and wakes for a command (the sender unparks it), for a
//! settled call (libbeam's settled callback unparks it) or for the earliest
//! deadline it tracks. After every wake it polls every pending call, because
//! the callback doesn't say which call settled and because libbeam doesn't
//! announce what settles inside our own cancels, stops and deletes.

use std::cell::RefCell;
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::rc::Rc;
use std::sync::mpsc::{self, Receiver, TryRecvError};
use std::sync::{Arc, RwLock};
use std::thread::{self, JoinHandle, Thread};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use libbeam::{Call, Engine, EngineOptions, ErrorCode, Isolate, IsolateOptions, OnLoad, Reclamation, VirtualTime};
use serde::Serialize;
use tokio::sync::oneshot;
use tracing::{info, warn};

use crate::config::{Clock, WorkerSettings};
use crate::manifest::{Entrypoint, Language, Manifest, Protocol, VersionId};
use crate::names::{FunctionName, ModuleName, WorkerName};
use crate::protocol;

/// libbeam admits at most 64 outstanding calls per Isolate.
const CALL_SLOTS: usize = 64;
const MIN_PROBE_TIMEOUT: Duration = Duration::from_secs(10);
/// Marks the request a deploy sends a new version before it gets traffic.
pub const PROBE_HEADER: &str = "x-midgard-probe";
const RESTART_BACKOFF: Duration = Duration::from_secs(1);
/// How long a call we stopped waiting for may take to settle before we let
/// go of its handle anyway.
const ABANDON_GRACE: Duration = Duration::from_secs(5);

#[derive(Debug, Clone, Copy)]
pub struct EngineConfig {
    /// libbeam worker threads; 0 means one per CPU.
    pub worker_threads: u32,
}

/// A version ready to load: its checked manifest, its modules' bytes in
/// manifest order, and how it runs.
#[derive(Debug)]
pub struct DeployPlan {
    pub version: VersionId,
    pub manifest: Manifest,
    pub modules: Vec<Arc<[u8]>>,
    pub settings: WorkerSettings,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum DeployResult {
    Created,
    Replaced,
    Unchanged,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DeployReport {
    pub result: DeployResult,
    pub version: VersionId,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub previous: Option<VersionId>,
    pub load_ms: f64,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub probe_ms: Option<f64>,
}

#[derive(Debug, Clone, thiserror::Error)]
pub enum DeployError {
    #[error("libbeam refused the Isolate: {0}")]
    Isolate(libbeam::Error),
    #[error("libbeam refused the modules: {0}")]
    Load(libbeam::Error),
    #[error("the probe (GET /) failed: {0}")]
    Probe(String),
    #[error("the worker was removed before this version went live")]
    Removed,
    #[error("the runtime is shutting down")]
    ShuttingDown,
    #[error("the engine thread stopped")]
    EngineGone,
}

/// Why an invocation produced no result.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum CallFailure {
    #[error("no version of this worker is deployed")]
    NotDeployed,
    #[error("the worker's queue is full")]
    Overloaded,
    #[error("the worker is restarting")]
    Restarting,
    #[error("the runtime is shutting down")]
    ShuttingDown,
    #[error("the call missed its deadline")]
    Timeout,
    #[error("the call raised: {0}")]
    Crashed(String),
    #[error("the call ran out of work units: {0}")]
    WorkLimit(String),
    #[error("the call ran out of memory: {0}")]
    MemoryLimit(String),
    #[error("libbeam refused the call: {0}")]
    Rejected(String),
    #[error("the worker's protocol changed; retry")]
    ProtocolChanged,
    #[error("internal error: {0}")]
    Internal(String),
}

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum TimeError {
    #[error("no version of this worker is deployed")]
    NotDeployed,
    #[error("{0}")]
    Refused(String),
    #[error("the engine thread stopped")]
    EngineGone,
}

/// What an invocation calls.
#[derive(Debug, Clone)]
pub enum Target {
    /// The worker's entrypoint, with input framed for `protocol`.
    Entrypoint(Protocol),
    /// Any binary arity-one function (the control API's raw calls).
    Function { module: ModuleName, function: FunctionName },
}

#[derive(Debug)]
pub struct Invocation {
    pub worker: WorkerName,
    pub target: Target,
    pub input: Vec<u8>,
    /// Overrides the worker's request timeout.
    pub timeout: Option<Duration>,
    pub request_id: u64,
}

#[derive(Debug, Clone, Copy, Default, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Stats {
    pub requests: u64,
    pub responses: u64,
    pub failures: u64,
    pub timeouts: u64,
    pub overloaded: u64,
    pub restarts: u64,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Memory {
    pub current_bytes: usize,
    pub peak_bytes: usize,
    pub limit_bytes: usize,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum WorkerState {
    Live,
    Restarting,
    Deploying,
}

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct WorkerStatus {
    pub name: WorkerName,
    pub state: WorkerState,
    pub version: Option<VersionId>,
    pub application: Option<String>,
    pub language: Option<Language>,
    pub entrypoint: Option<Entrypoint>,
    pub modules: usize,
    pub bytes: usize,
    pub settings: WorkerSettings,
    pub deployed_at_ms: Option<u64>,
    pub in_flight: usize,
    pub queued: usize,
    pub draining: usize,
    pub memory: Option<Memory>,
    pub stats: Stats,
}

type Reply<T> = oneshot::Sender<T>;
type DeployReply = Reply<Result<DeployReport, DeployError>>;

enum Command {
    Deploy { name: WorkerName, plan: Box<DeployPlan>, reply: DeployReply },
    Remove { name: WorkerName, reply: Reply<bool> },
    Invoke { invocation: Invocation, reply: Reply<Result<Vec<u8>, CallFailure>> },
    AdvanceTime { name: WorkerName, milliseconds: u64, reply: Reply<Result<(), TimeError>> },
    Status { reply: Reply<Vec<WorkerStatus>> },
    Shutdown { reply: Reply<()> },
}

struct Shared {
    commands: mpsc::Sender<Command>,
    thread: Thread,
    routes: Arc<RwLock<HashMap<WorkerName, Protocol>>>,
}

/// Talks to the Engine thread. Cheap to clone and `Send`.
#[derive(Clone)]
pub struct EngineHandle {
    shared: Arc<Shared>,
}

impl EngineHandle {
    /// Starts the Engine thread and waits for its Engine.
    pub fn start(config: EngineConfig) -> Result<(EngineHandle, JoinHandle<()>), libbeam::Error> {
        let (commands, receiver) = mpsc::channel();
        let (created, creation) = mpsc::channel();
        let routes = Arc::new(RwLock::new(HashMap::new()));
        let thread_routes = Arc::clone(&routes);
        let join = thread::Builder::new()
            .name("midgard-engine".into())
            .spawn(move || {
                let me = thread::current();
                let options = EngineOptions { worker_threads: config.worker_threads, ..EngineOptions::default() };
                match Engine::with_settled(options, move || me.unpark()) {
                    Ok(engine) => {
                        let _ = created.send(Ok(()));
                        EngineThread::new(engine, thread_routes).run(receiver);
                    }
                    Err(error) => {
                        let _ = created.send(Err(error));
                    }
                }
            })
            .map_err(|error| libbeam::Error {
                code: ErrorCode::Internal,
                message: format!("cannot spawn the engine thread: {error}"),
            })?;
        let thread = join.thread().clone();
        match creation.recv() {
            Ok(Ok(())) => Ok((EngineHandle { shared: Arc::new(Shared { commands, thread, routes }) }, join)),
            Ok(Err(error)) => Err(error),
            Err(_) => Err(libbeam::Error { code: ErrorCode::Internal, message: "the engine thread died".into() }),
        }
    }

    fn send(&self, command: Command) -> bool {
        let sent = self.shared.commands.send(command).is_ok();
        self.shared.thread.unpark();
        sent
    }

    /// The live version's protocol, if the worker has one.
    pub fn protocol(&self, worker: &WorkerName) -> Option<Protocol> {
        self.shared.routes.read().unwrap().get(worker).copied()
    }

    pub async fn deploy(&self, name: WorkerName, plan: DeployPlan) -> Result<DeployReport, DeployError> {
        let (reply, answer) = oneshot::channel();
        if !self.send(Command::Deploy { name, plan: Box::new(plan), reply }) {
            return Err(DeployError::EngineGone);
        }
        answer.await.unwrap_or(Err(DeployError::EngineGone))
    }

    /// True when the worker existed.
    pub async fn remove(&self, name: WorkerName) -> bool {
        let (reply, answer) = oneshot::channel();
        self.send(Command::Remove { name, reply }) && answer.await.unwrap_or(false)
    }

    pub async fn invoke(&self, invocation: Invocation) -> Result<Vec<u8>, CallFailure> {
        let (reply, answer) = oneshot::channel();
        if !self.send(Command::Invoke { invocation, reply }) {
            return Err(CallFailure::Internal("the engine thread stopped".into()));
        }
        answer.await.unwrap_or_else(|_| Err(CallFailure::Internal("the engine thread stopped".into())))
    }

    pub async fn advance_time(&self, name: WorkerName, milliseconds: u64) -> Result<(), TimeError> {
        let (reply, answer) = oneshot::channel();
        if !self.send(Command::AdvanceTime { name, milliseconds, reply }) {
            return Err(TimeError::EngineGone);
        }
        answer.await.unwrap_or(Err(TimeError::EngineGone))
    }

    pub async fn status(&self) -> Vec<WorkerStatus> {
        let (reply, answer) = oneshot::channel();
        if !self.send(Command::Status { reply }) {
            return Vec::new();
        }
        answer.await.unwrap_or_default()
    }

    /// Finishes in-flight calls, reclaims every Isolate and shuts the Engine
    /// down. New requests and deploys are refused meanwhile.
    pub async fn shutdown(&self) {
        let (reply, answer) = oneshot::channel();
        if self.send(Command::Shutdown { reply }) {
            let _ = answer.await;
        }
    }
}

// --- The Engine thread -----------------------------------------------------

enum Waiter {
    Request {
        reply: Reply<Result<Vec<u8>, CallFailure>>,
        request_id: u64,
    },
    Probe,
    /// Answered already (deadline or departed client); kept until it settles
    /// so the Isolate's call slots and draining stay accurate.
    Abandoned {
        since: Instant,
    },
}

struct InFlight {
    call: Call,
    deadline: Instant,
    waiter: Waiter,
}

struct Queued {
    invocation: Invocation,
    reply: Reply<Result<Vec<u8>, CallFailure>>,
    deadline: Instant,
}

/// One loaded version of a worker: an Isolate, or none while it restarts.
struct Version {
    worker: WorkerName,
    plan: Arc<DeployPlan>,
    isolate: Option<Isolate>,
    started: bool,
    /// The Isolate closed on its own; it is replaced once its calls settle.
    dead: bool,
    restart_at: Option<Instant>,
    calls: Vec<InFlight>,
    queue: VecDeque<Queued>,
    deployed_at: SystemTime,
    stats: Rc<RefCell<Stats>>,
}

struct Deploying {
    version: Version,
    reply: DeployReply,
    load_ms: f64,
    probe_started: Instant,
}

/// What to do with a call that hasn't settled.
enum Pending {
    Keep,
    Release,
    ProbeTimedOut,
}

#[derive(Default)]
struct Worker {
    live: Option<Version>,
    deploying: Option<Deploying>,
    deploys: VecDeque<(Box<DeployPlan>, DeployReply)>,
    stats: Rc<RefCell<Stats>>,
}

/// Field order is drop order: the reclamation handle goes before its Isolate.
struct Reclaiming {
    reclamation: Reclamation,
    #[allow(dead_code)]
    isolate: Isolate,
}

struct EngineThread {
    engine: Engine,
    workers: BTreeMap<WorkerName, Worker>,
    retiring: Vec<Version>,
    reclaiming: Vec<Reclaiming>,
    routes: Arc<RwLock<HashMap<WorkerName, Protocol>>>,
    shutting_down: Option<Vec<Reply<()>>>,
}

/// `GET /`, marked with [`PROBE_HEADER`]. A real request, not an empty frame:
/// the SDKs reject an empty frame before any of the worker's code runs, and
/// what fails only once that code runs (a module the group lacks, an
/// instruction libbeam refuses) would otherwise reach the first user instead.
fn probe_request() -> Vec<u8> {
    protocol::encode_request(&protocol::Request {
        method: "GET",
        path: "/",
        query: "",
        headers: vec![(PROBE_HEADER, b"1")],
        body: b"",
    })
    .expect("the probe request is within the protocol's limits")
}

fn millis(duration: Duration) -> f64 {
    duration.as_secs_f64() * 1000.0
}

fn isolate_options(settings: &WorkerSettings) -> IsolateOptions {
    IsolateOptions {
        memory_limit_bytes: settings.limits.memory_bytes(),
        invocation_work_limit: settings.limits.work_units,
        virtual_time: match settings.clock {
            Clock::Real => None,
            Clock::Virtual { epoch_ms, auto_advance } => {
                Some(VirtualTime { epoch_milliseconds: epoch_ms, auto_advance })
            }
        },
    }
}

/// Creates an Isolate and admits the whole module group, or neither.
fn instantiate(engine: &Engine, plan: &DeployPlan) -> Result<Isolate, DeployError> {
    let mut isolate = engine.create_isolate(&isolate_options(&plan.settings)).map_err(DeployError::Isolate)?;
    let modules: Vec<&[u8]> = plan.modules.iter().map(|module| &module[..]).collect();
    isolate.load_modules(&modules, OnLoad::DeferDeniedNif).map_err(DeployError::Load)?;
    Ok(isolate)
}

fn failure(error: libbeam::Error) -> CallFailure {
    match error.code {
        ErrorCode::Exception => CallFailure::Crashed(error.message),
        ErrorCode::WorkLimit => CallFailure::WorkLimit(error.message),
        ErrorCode::MemoryLimit => CallFailure::MemoryLimit(error.message),
        ErrorCode::Closed => CallFailure::Restarting,
        ErrorCode::Limit | ErrorCode::InvalidArgument => CallFailure::Rejected(error.message),
        _ => CallFailure::Internal(error.to_string()),
    }
}

fn stop(isolate: Isolate, reclaiming: &mut Vec<Reclaiming>) {
    let mut isolate = isolate;
    match isolate.stop() {
        Ok(reclamation) => reclaiming.push(Reclaiming { reclamation, isolate }),
        // Already closed: deleting the handle drains what is left.
        Err(_) => drop(isolate),
    }
}

impl Version {
    fn new(worker: WorkerName, plan: Arc<DeployPlan>, isolate: Isolate, stats: Rc<RefCell<Stats>>) -> Version {
        Version {
            worker,
            plan,
            isolate: Some(isolate),
            started: false,
            dead: false,
            restart_at: None,
            calls: Vec::new(),
            queue: VecDeque::new(),
            deployed_at: SystemTime::now(),
            stats,
        }
    }

    fn id(&self) -> VersionId {
        self.plan.version
    }

    fn timeout(&self, invocation: &Invocation) -> Duration {
        invocation.timeout.unwrap_or_else(|| self.plan.settings.limits.request_timeout())
    }

    fn can_call(&self) -> bool {
        self.isolate.is_some() && !self.dead && self.calls.len() < CALL_SLOTS
    }

    fn issue(&mut self, target: &Target, input: &[u8]) -> Result<Call, libbeam::Error> {
        let entry = &self.plan.manifest.entrypoint;
        let (module, function) = match target {
            Target::Entrypoint(_) => (entry.module.as_str(), entry.function.as_str()),
            Target::Function { module, function } => (module.as_str(), function.as_str()),
        };
        let isolate = self.isolate.as_mut().expect("issue needs an Isolate");
        let call =
            if self.started { isolate.call(module, function, input) } else { isolate.start(module, function, input) }?;
        self.started = true;
        Ok(call)
    }

    /// Admits a request now if a call slot is free, or queues it. Ok(None)
    /// means admitted or queued; Some gives the request back to answer.
    fn admit(&mut self, queued: Queued) -> Option<(Queued, CallFailure)> {
        if !self.queue.is_empty() || !self.can_call() {
            return self.enqueue(queued);
        }
        match self.issue(&queued.invocation.target, &queued.invocation.input) {
            Ok(call) => {
                let waiter = Waiter::Request { reply: queued.reply, request_id: queued.invocation.request_id };
                self.calls.push(InFlight { call, deadline: queued.deadline, waiter });
                None
            }
            Err(error) if error.code == ErrorCode::Full => self.enqueue(queued),
            Err(error) if error.code == ErrorCode::Closed => {
                self.dead = true;
                self.enqueue(queued)
            }
            Err(error) => Some((queued, failure(error))),
        }
    }

    fn enqueue(&mut self, queued: Queued) -> Option<(Queued, CallFailure)> {
        if self.queue.len() >= self.plan.settings.limits.max_queued() {
            if self.dead || self.isolate.is_none() {
                return Some((queued, CallFailure::Restarting));
            }
            self.stats.borrow_mut().overloaded += 1;
            return Some((queued, CallFailure::Overloaded));
        }
        self.queue.push_back(queued);
        None
    }

    /// Moves queued requests into free call slots, oldest first.
    fn dispatch(&mut self, now: Instant) {
        while self.can_call() {
            let Some(queued) = self.queue.pop_front() else { break };
            if queued.deadline <= now {
                self.stats.borrow_mut().timeouts += 1;
                let _ = queued.reply.send(Err(CallFailure::Timeout));
                continue;
            }
            match self.issue(&queued.invocation.target, &queued.invocation.input) {
                Ok(call) => {
                    let waiter = Waiter::Request { reply: queued.reply, request_id: queued.invocation.request_id };
                    self.calls.push(InFlight { call, deadline: queued.deadline, waiter });
                }
                Err(error) if error.code == ErrorCode::Full => {
                    self.queue.push_front(queued);
                    break;
                }
                Err(error) if error.code == ErrorCode::Closed => {
                    self.dead = true;
                    self.queue.push_front(queued);
                    break;
                }
                Err(error) => {
                    self.stats.borrow_mut().failures += 1;
                    let _ = queued.reply.send(Err(failure(error)));
                }
            }
        }
    }

    /// Answers every settled call, times out late ones and cancels those
    /// nobody waits for. Returns the probe's outcome once it has one.
    fn poll(&mut self, now: Instant) -> Option<Result<(), String>> {
        let mut probe = None;
        let mut index = 0;
        while index < self.calls.len() {
            let outcome = self.calls[index].call.poll().map(|outcome| outcome.map(<[u8]>::to_vec));
            let release = match outcome {
                Some(outcome) => {
                    if let Some(result) = self.settle(index, outcome) {
                        probe = Some(result);
                    }
                    true
                }
                None => match self.check_pending(index, now) {
                    Pending::Keep => false,
                    Pending::Release => true,
                    Pending::ProbeTimedOut => {
                        probe = Some(Err("the entrypoint didn't answer in time".into()));
                        false
                    }
                },
            };
            if release {
                self.calls.swap_remove(index);
            } else {
                index += 1;
            }
        }
        probe
    }

    fn settle(&mut self, index: usize, outcome: Result<Vec<u8>, libbeam::Error>) -> Option<Result<(), String>> {
        if outcome.is_err() {
            // Any limit/denial failure with an escaped child can close the
            // Isolate, not only MemoryLimit or Closed.
            self.check_closed();
        }
        let waiter = std::mem::replace(&mut self.calls[index].waiter, Waiter::Abandoned { since: Instant::now() });
        match waiter {
            Waiter::Request { reply, request_id } => {
                let mut stats = self.stats.borrow_mut();
                match &outcome {
                    Ok(_) => stats.responses += 1,
                    Err(error) => {
                        stats.failures += 1;
                        warn!(worker = %self.worker, version = %self.plan.version.0.short(), request_id,
                              error = %error, "call failed");
                    }
                }
                let _ = reply.send(outcome.map_err(failure));
                None
            }
            // Any response passes, whatever its status: the probe asks whether
            // the version runs, not whether `/` succeeds.
            Waiter::Probe => Some(match outcome {
                Ok(frame) => match protocol::decode_response(&frame) {
                    Ok(_) => Ok(()),
                    Err(_) => {
                        Err("the entrypoint answered with something other than a midgard.bytes.v1 response frame"
                            .into())
                    }
                },
                Err(error) => Err(error.to_string()),
            }),
            Waiter::Abandoned { .. } => None,
        }
    }

    fn check_pending(&mut self, index: usize, now: Instant) -> Pending {
        let in_flight = &mut self.calls[index];
        let late = in_flight.deadline <= now;
        let (abandon, timed_out) = match &in_flight.waiter {
            Waiter::Request { reply, .. } if reply.is_closed() => (true, false),
            Waiter::Request { .. } => (late, late),
            Waiter::Probe => (late, late),
            Waiter::Abandoned { since } => {
                return if now.duration_since(*since) >= ABANDON_GRACE { Pending::Release } else { Pending::Keep };
            }
        };
        if !abandon {
            return Pending::Keep;
        }
        let _ = in_flight.call.cancel();
        match std::mem::replace(&mut in_flight.waiter, Waiter::Abandoned { since: now }) {
            Waiter::Request { reply, request_id } if timed_out => {
                self.stats.borrow_mut().timeouts += 1;
                warn!(worker = %self.worker, request_id, "call missed its deadline; cancelled");
                let _ = reply.send(Err(CallFailure::Timeout));
                Pending::Keep
            }
            Waiter::Probe => Pending::ProbeTimedOut,
            _ => Pending::Keep,
        }
    }

    fn check_closed(&mut self) {
        let closed = match self.isolate.as_mut() {
            Some(isolate) => isolate.resource_usage().map(|usage| usage.closed).unwrap_or(true),
            None => false,
        };
        if closed && !self.dead {
            warn!(worker = %self.worker, version = %self.plan.version.0.short(), "the Isolate closed; restarting it");
            self.dead = true;
        }
    }

    /// Replaces a dead Isolate once its calls have settled, at most once per
    /// backoff period.
    fn restart(&mut self, engine: &Engine, reclaiming: &mut Vec<Reclaiming>, now: Instant) {
        if self.dead && self.calls.is_empty() {
            if let Some(isolate) = self.isolate.take() {
                stop(isolate, reclaiming);
            }
            self.dead = false;
            self.started = false;
            let earliest = self.restart_at.map_or(now, |at| at.max(now));
            self.restart_at = Some(earliest);
        }
        if self.isolate.is_some() {
            return;
        }
        let Some(at) = self.restart_at else { return };
        if now < at {
            return;
        }
        match instantiate(engine, &self.plan) {
            Ok(isolate) => {
                self.isolate = Some(isolate);
                self.restart_at = Some(now + RESTART_BACKOFF);
                self.stats.borrow_mut().restarts += 1;
                info!(worker = %self.worker, version = %self.plan.version.0.short(), "restarted the Isolate");
            }
            Err(error) => {
                warn!(worker = %self.worker, error = %error, "cannot restart the Isolate; retrying");
                self.restart_at = Some(now + RESTART_BACKOFF);
            }
        }
    }

    fn next_deadline(&self) -> Option<Instant> {
        let calls = self.calls.iter().map(|c| match c.waiter {
            Waiter::Abandoned { since } => since + ABANDON_GRACE,
            _ => c.deadline,
        });
        let queued = self.queue.iter().map(|q| q.deadline);
        let restart = self.restart_at.filter(|_| self.isolate.is_none());
        calls.chain(queued).chain(restart).min()
    }

    fn fail_queued(&mut self, failure: CallFailure) {
        for queued in self.queue.drain(..) {
            let _ = queued.reply.send(Err(failure.clone()));
        }
    }
}

impl EngineThread {
    fn new(engine: Engine, routes: Arc<RwLock<HashMap<WorkerName, Protocol>>>) -> EngineThread {
        EngineThread {
            engine,
            workers: BTreeMap::new(),
            retiring: Vec::new(),
            reclaiming: Vec::new(),
            routes,
            shutting_down: None,
        }
    }

    fn run(mut self, commands: Receiver<Command>) {
        loop {
            loop {
                match commands.try_recv() {
                    Ok(command) => self.handle(command),
                    Err(TryRecvError::Empty) => break,
                    Err(TryRecvError::Disconnected) => {
                        self.begin_shutdown(None);
                        break;
                    }
                }
            }
            self.poll(Instant::now());
            if self.shutting_down.is_some() && self.idle() {
                self.finish_shutdown();
                return;
            }
            match self.next_deadline() {
                Some(deadline) => {
                    let now = Instant::now();
                    if deadline > now {
                        thread::park_timeout(deadline - now);
                    }
                }
                None => thread::park(),
            }
        }
    }

    fn handle(&mut self, command: Command) {
        match command {
            Command::Deploy { name, plan, reply } => self.deploy(name, plan, reply),
            Command::Remove { name, reply } => {
                let _ = reply.send(self.remove(&name));
            }
            Command::Invoke { invocation, reply } => self.invoke(invocation, reply),
            Command::AdvanceTime { name, milliseconds, reply } => {
                let result = match self.workers.get_mut(&name).and_then(|w| w.live.as_mut()) {
                    None => Err(TimeError::NotDeployed),
                    Some(version) => match version.isolate.as_mut() {
                        None => Err(TimeError::Refused("the worker is restarting".into())),
                        Some(isolate) => {
                            isolate.advance_time(milliseconds).map_err(|error| TimeError::Refused(error.to_string()))
                        }
                    },
                };
                let _ = reply.send(result);
            }
            Command::Status { reply } => {
                let _ = reply.send(self.status());
            }
            Command::Shutdown { reply } => self.begin_shutdown(Some(reply)),
        }
    }

    fn deploy(&mut self, name: WorkerName, plan: Box<DeployPlan>, reply: DeployReply) {
        if self.shutting_down.is_some() {
            let _ = reply.send(Err(DeployError::ShuttingDown));
            return;
        }
        self.workers.entry(name.clone()).or_default().deploys.push_back((plan, reply));
        self.next_deploy(&name);
    }

    fn begin_deploy(&mut self, name: WorkerName, plan: Box<DeployPlan>, reply: DeployReply) {
        let worker = self.workers.get_mut(&name).expect("deploying to a known worker");
        let unchanged =
            worker.live.as_ref().is_some_and(|live| live.id() == plan.version && live.plan.settings == plan.settings);
        let stats = Rc::clone(&worker.stats);
        if unchanged {
            let report = DeployReport {
                result: DeployResult::Unchanged,
                version: plan.version,
                previous: None,
                load_ms: 0.0,
                probe_ms: None,
            };
            let _ = reply.send(Ok(report));
            return;
        }
        let started = Instant::now();
        let plan: Arc<DeployPlan> = Arc::from(plan);
        let isolate = match instantiate(&self.engine, &plan) {
            Ok(isolate) => isolate,
            Err(error) => {
                warn!(worker = %name, version = %plan.version.0.short(), error = %error, "deploy refused");
                let _ = reply.send(Err(error));
                return;
            }
        };
        let load_ms = millis(started.elapsed());
        let mut version = Version::new(name.clone(), Arc::clone(&plan), isolate, stats);
        if plan.manifest.entrypoint.protocol == Protocol::RawBytesV1 {
            // No safe probe for raw bytes: the first request starts it.
            self.promote(&name, version, reply, load_ms, None);
            return;
        }
        let timeout = plan.settings.limits.request_timeout().max(MIN_PROBE_TIMEOUT);
        match version.issue(&Target::Entrypoint(Protocol::MidgardBytesV1), &probe_request()) {
            Ok(call) => {
                version.calls.push(InFlight { call, deadline: Instant::now() + timeout, waiter: Waiter::Probe });
                let deploying = Deploying { version, reply, load_ms, probe_started: Instant::now() };
                self.workers.get_mut(&name).expect("deploying to a known worker").deploying = Some(deploying);
            }
            Err(error) => {
                warn!(worker = %name, version = %plan.version.0.short(), error = %error, "deploy refused");
                let _ = reply.send(Err(DeployError::Probe(error.to_string())));
                if let Some(isolate) = version.isolate.take() {
                    stop(isolate, &mut self.reclaiming);
                }
            }
        }
    }

    /// Starts queued deploys until one has to wait for its probe.
    fn next_deploy(&mut self, name: &WorkerName) {
        loop {
            let Some(worker) = self.workers.get_mut(name) else { return };
            if worker.deploying.is_some() {
                return;
            }
            let Some((plan, reply)) = worker.deploys.pop_front() else { break };
            self.begin_deploy(name.clone(), plan, reply);
        }
        self.forget_if_empty(name);
    }

    /// Makes `version` the worker's live version in one step.
    fn promote(
        &mut self,
        name: &WorkerName,
        mut version: Version,
        reply: DeployReply,
        load_ms: f64,
        probe_ms: Option<f64>,
    ) {
        let worker = self.workers.get_mut(name).expect("promoting a known worker");
        let protocol = version.plan.manifest.entrypoint.protocol;
        let mut previous = worker.live.take();
        if let Some(previous) = previous.as_mut() {
            // Queued requests were never admitted to the old version, so they
            // go to the new one, unless their frames no longer fit it.
            for queued in previous.queue.drain(..) {
                match queued.invocation.target {
                    Target::Entrypoint(framed) if framed != protocol => {
                        let _ = queued.reply.send(Err(CallFailure::ProtocolChanged));
                    }
                    _ => version.queue.push_back(queued),
                }
            }
        }
        let report = DeployReport {
            result: if previous.is_some() { DeployResult::Replaced } else { DeployResult::Created },
            version: version.id(),
            previous: previous.as_ref().map(Version::id),
            load_ms,
            probe_ms,
        };
        info!(worker = %name, version = %version.id().0.short(), result = ?report.result,
              modules = version.plan.modules.len(), bytes = version.plan.manifest.total_bytes(),
              load_ms = format!("{load_ms:.1}"), "deployed");
        worker.live = Some(version);
        self.routes.write().unwrap().insert(name.clone(), protocol);
        let _ = reply.send(Ok(report));
        if let Some(previous) = previous {
            self.retiring.push(previous);
        }
    }

    fn remove(&mut self, name: &WorkerName) -> bool {
        let Some(mut worker) = self.workers.remove(name) else { return false };
        self.routes.write().unwrap().remove(name);
        for (_, reply) in worker.deploys.drain(..) {
            let _ = reply.send(Err(DeployError::Removed));
        }
        if let Some(mut deploying) = worker.deploying.take() {
            let _ = deploying.reply.send(Err(DeployError::Removed));
            let now = Instant::now();
            for in_flight in &mut deploying.version.calls {
                let _ = in_flight.call.cancel();
                in_flight.waiter = Waiter::Abandoned { since: now };
            }
            self.retiring.push(deploying.version);
        }
        let existed = worker.live.is_some();
        if let Some(mut live) = worker.live.take() {
            live.fail_queued(CallFailure::NotDeployed);
            info!(worker = %name, version = %live.id().0.short(), "removed; draining");
            self.retiring.push(live);
        }
        existed
    }

    fn forget_if_empty(&mut self, name: &WorkerName) {
        let empty =
            self.workers.get(name).is_some_and(|w| w.live.is_none() && w.deploying.is_none() && w.deploys.is_empty());
        if empty {
            self.workers.remove(name);
        }
    }

    fn invoke(&mut self, invocation: Invocation, reply: Reply<Result<Vec<u8>, CallFailure>>) {
        if self.shutting_down.is_some() {
            let _ = reply.send(Err(CallFailure::ShuttingDown));
            return;
        }
        let Some(version) = self.workers.get_mut(&invocation.worker).and_then(|w| w.live.as_mut()) else {
            let _ = reply.send(Err(CallFailure::NotDeployed));
            return;
        };
        if let Target::Entrypoint(protocol) = invocation.target
            && protocol != version.plan.manifest.entrypoint.protocol
        {
            let _ = reply.send(Err(CallFailure::ProtocolChanged));
            return;
        }
        version.stats.borrow_mut().requests += 1;
        let deadline = Instant::now() + version.timeout(&invocation);
        if let Some((queued, failure)) = version.admit(Queued { invocation, reply, deadline }) {
            if failure != CallFailure::Overloaded {
                version.stats.borrow_mut().failures += 1;
            }
            let _ = queued.reply.send(Err(failure));
        }
    }

    fn poll(&mut self, now: Instant) {
        let names: Vec<WorkerName> = self.workers.keys().cloned().collect();
        for name in names {
            self.poll_deploy(&name, now);
            if let Some(worker) = self.workers.get_mut(&name)
                && let Some(live) = worker.live.as_mut()
            {
                live.poll(now);
                live.restart(&self.engine, &mut self.reclaiming, now);
                live.dispatch(now);
            }
        }
        let mut index = 0;
        while index < self.retiring.len() {
            let version = &mut self.retiring[index];
            version.poll(now);
            if version.calls.is_empty() {
                let mut version = self.retiring.swap_remove(index);
                version.fail_queued(CallFailure::NotDeployed);
                if let Some(isolate) = version.isolate.take() {
                    info!(worker = %version.worker, version = %version.id().0.short(), "drained; reclaiming");
                    stop(isolate, &mut self.reclaiming);
                }
            } else {
                index += 1;
            }
        }
        self.reclaiming.retain_mut(|r| match r.reclamation.poll() {
            None => true,
            Some(Ok(())) => false,
            Some(Err(error)) => {
                warn!(error = %error, "reclamation failed");
                false
            }
        });
    }

    fn poll_deploy(&mut self, name: &WorkerName, now: Instant) {
        let Some(worker) = self.workers.get_mut(name) else { return };
        let Some(deploying) = worker.deploying.as_mut() else { return };
        let Some(probe) = deploying.version.poll(now) else { return };
        let deploying = worker.deploying.take().expect("checked above");
        let probe_ms = millis(deploying.probe_started.elapsed());
        match probe {
            Ok(()) => self.promote(name, deploying.version, deploying.reply, deploying.load_ms, Some(probe_ms)),
            Err(message) => {
                warn!(worker = %name, version = %deploying.version.id().0.short(), error = %message, "deploy refused");
                let _ = deploying.reply.send(Err(DeployError::Probe(message)));
                self.retiring.push(deploying.version);
            }
        }
        self.next_deploy(name);
    }

    fn next_deadline(&self) -> Option<Instant> {
        let workers = self.workers.values().flat_map(|w| {
            let live = w.live.as_ref().and_then(Version::next_deadline);
            let deploying = w.deploying.as_ref().and_then(|d| d.version.next_deadline());
            live.into_iter().chain(deploying)
        });
        let retiring = self.retiring.iter().filter_map(Version::next_deadline);
        workers.chain(retiring).min()
    }

    fn status(&mut self) -> Vec<WorkerStatus> {
        let draining = |name: &WorkerName, retiring: &[Version]| retiring.iter().filter(|v| &v.worker == name).count();
        let mut statuses = Vec::with_capacity(self.workers.len());
        for (name, worker) in &mut self.workers {
            let stats = *worker.stats.borrow();
            let draining = draining(name, &self.retiring);
            let Some(live) = worker.live.as_mut() else {
                statuses.push(WorkerStatus {
                    name: name.clone(),
                    state: WorkerState::Deploying,
                    version: None,
                    application: None,
                    language: None,
                    entrypoint: None,
                    modules: 0,
                    bytes: 0,
                    settings: WorkerSettings::default(),
                    deployed_at_ms: None,
                    in_flight: 0,
                    queued: 0,
                    draining,
                    memory: None,
                    stats,
                });
                continue;
            };
            let memory = live.isolate.as_mut().and_then(|isolate| isolate.resource_usage().ok()).map(|usage| Memory {
                current_bytes: usage.memory_current,
                peak_bytes: usage.memory_peak,
                limit_bytes: usage.memory_limit_bytes,
            });
            let manifest = &live.plan.manifest;
            statuses.push(WorkerStatus {
                name: name.clone(),
                state: if live.isolate.is_some() && !live.dead { WorkerState::Live } else { WorkerState::Restarting },
                version: Some(live.id()),
                application: Some(manifest.application.clone()),
                language: Some(manifest.language),
                entrypoint: Some(manifest.entrypoint.clone()),
                modules: manifest.modules.len(),
                bytes: manifest.total_bytes(),
                settings: live.plan.settings,
                deployed_at_ms: live.deployed_at.duration_since(UNIX_EPOCH).ok().map(|d| d.as_millis() as u64),
                in_flight: live.calls.iter().filter(|c| matches!(c.waiter, Waiter::Request { .. })).count(),
                queued: live.queue.len(),
                draining,
                memory,
                stats,
            });
        }
        statuses
    }

    fn begin_shutdown(&mut self, reply: Option<Reply<()>>) {
        let waiters = self.shutting_down.get_or_insert_with(Vec::new);
        if let Some(reply) = reply {
            waiters.push(reply);
        }
        let workers = std::mem::take(&mut self.workers);
        if !workers.is_empty() {
            info!(workers = workers.len(), "shutting down; draining in-flight calls");
        }
        self.routes.write().unwrap().clear();
        for (_, mut worker) in workers {
            for (_, reply) in worker.deploys.drain(..) {
                let _ = reply.send(Err(DeployError::ShuttingDown));
            }
            if let Some(mut deploying) = worker.deploying.take() {
                let _ = deploying.reply.send(Err(DeployError::ShuttingDown));
                let now = Instant::now();
                for in_flight in &mut deploying.version.calls {
                    let _ = in_flight.call.cancel();
                    in_flight.waiter = Waiter::Abandoned { since: now };
                }
                self.retiring.push(deploying.version);
            }
            if let Some(mut live) = worker.live.take() {
                live.fail_queued(CallFailure::ShuttingDown);
                self.retiring.push(live);
            }
        }
    }

    fn idle(&self) -> bool {
        self.workers.is_empty() && self.retiring.is_empty() && self.reclaiming.is_empty()
    }

    fn finish_shutdown(self) {
        let EngineThread { mut engine, shutting_down, .. } = self;
        if let Err(error) = engine.shutdown() {
            warn!(error = %error, "the Engine didn't shut down cleanly");
        }
        drop(engine);
        info!("engine stopped");
        for reply in shutting_down.unwrap_or_default() {
            let _ = reply.send(());
        }
    }
}
