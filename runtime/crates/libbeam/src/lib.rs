//! Safe Rust over libbeam's C API (libbeam RFD0004).
//!
//! An [`Engine`] runs [`Isolate`]s on its worker threads. Each Isolate loads
//! one module group and answers binary arity-one [`Call`]s. Like the C API
//! underneath, every handle belongs to the thread that created the Engine, its
//! control thread, so none of these types is `Send`: a host owns them on one
//! thread and talks to that thread through channels.
//!
//! A host that waits on libbeam and on other work at once passes a settled
//! callback to [`Engine::with_settled`]. libbeam calls it from a worker after
//! calls settle, outside its locks; it should only wake the control thread,
//! which then polls its pending calls.

use std::ffi::{CStr, c_void};
use std::fmt;
use std::marker::PhantomData;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr::{NonNull, null, null_mut};
use std::time::Duration;

use libbeam_sys as sys;

// So `cargo test` compiles the README's example.
#[cfg(doctest)]
#[doc = include_str!("../README.md")]
struct ReadmeExample;

/// The C API version these bindings were written against; [`Engine::new`]
/// refuses a library built from any other.
pub const C_API_VERSION: u32 = sys::LIBBEAM_C_API_VERSION;

/// What went wrong, as libbeam reports it. Messages are bounded diagnostics,
/// such as a loader report naming an unresolved import.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Error {
    pub code: ErrorCode,
    pub message: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum ErrorCode {
    NotImplemented,
    InvalidArgument,
    InvalidBeam,
    Unsupported,
    InvalidState,
    Full,
    Limit,
    Closed,
    Cancelled,
    Exception,
    Timeout,
    Busy,
    Internal,
    MemoryLimit,
    WorkLimit,
    CapabilityDenied,
    /// A code newer than these bindings.
    Unknown(i32),
}

impl ErrorCode {
    fn from_raw(code: sys::libbeam_error_code) -> ErrorCode {
        match code {
            sys::LIBBEAM_ERROR_NOT_IMPLEMENTED => ErrorCode::NotImplemented,
            sys::LIBBEAM_ERROR_INVALID_ARGUMENT => ErrorCode::InvalidArgument,
            sys::LIBBEAM_ERROR_INVALID_BEAM => ErrorCode::InvalidBeam,
            sys::LIBBEAM_ERROR_UNSUPPORTED => ErrorCode::Unsupported,
            sys::LIBBEAM_ERROR_INVALID_STATE => ErrorCode::InvalidState,
            sys::LIBBEAM_ERROR_FULL => ErrorCode::Full,
            sys::LIBBEAM_ERROR_LIMIT => ErrorCode::Limit,
            sys::LIBBEAM_ERROR_CLOSED => ErrorCode::Closed,
            sys::LIBBEAM_ERROR_CANCELLED => ErrorCode::Cancelled,
            sys::LIBBEAM_ERROR_EXCEPTION => ErrorCode::Exception,
            sys::LIBBEAM_ERROR_TIMEOUT => ErrorCode::Timeout,
            sys::LIBBEAM_ERROR_BUSY => ErrorCode::Busy,
            sys::LIBBEAM_ERROR_INTERNAL => ErrorCode::Internal,
            sys::LIBBEAM_ERROR_MEMORY_LIMIT => ErrorCode::MemoryLimit,
            sys::LIBBEAM_ERROR_WORK_LIMIT => ErrorCode::WorkLimit,
            sys::LIBBEAM_ERROR_CAPABILITY_DENIED => ErrorCode::CapabilityDenied,
            other => ErrorCode::Unknown(other),
        }
    }

    /// A short, stable name for logs and APIs.
    pub fn as_str(self) -> &'static str {
        match self {
            ErrorCode::NotImplemented => "not_implemented",
            ErrorCode::InvalidArgument => "invalid_argument",
            ErrorCode::InvalidBeam => "invalid_beam",
            ErrorCode::Unsupported => "unsupported",
            ErrorCode::InvalidState => "invalid_state",
            ErrorCode::Full => "full",
            ErrorCode::Limit => "limit",
            ErrorCode::Closed => "closed",
            ErrorCode::Cancelled => "cancelled",
            ErrorCode::Exception => "exception",
            ErrorCode::Timeout => "timeout",
            ErrorCode::Busy => "busy",
            ErrorCode::Internal => "internal",
            ErrorCode::MemoryLimit => "memory_limit",
            ErrorCode::WorkLimit => "work_limit",
            ErrorCode::CapabilityDenied => "capability_denied",
            ErrorCode::Unknown(_) => "unknown",
        }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}: {}", self.code.as_str(), self.message)
    }
}

impl std::error::Error for Error {}

/// Turns a returned error into a `Result`, taking ownership of it.
fn check(raw: *mut sys::libbeam_error) -> Result<(), Error> {
    let Some(raw) = NonNull::new(raw) else {
        return Ok(());
    };
    // SAFETY: a non-NULL error is a live libbeam_error we now own; its message
    // is NUL-terminated and valid until we delete it, which we do last.
    unsafe {
        let code = ErrorCode::from_raw(sys::libbeam_error_code_of(raw.as_ptr()));
        let message =
            CStr::from_ptr(sys::libbeam_error_message(raw.as_ptr(), null_mut())).to_string_lossy().into_owned();
        sys::libbeam_error_delete(raw.as_ptr());
        Err(Error { code, message })
    }
}

/// `PhantomData` that makes a handle neither `Send` nor `Sync`: libbeam
/// accepts its calls only on the Engine's control thread.
type ControlThread = PhantomData<*const ()>;

/// Engine-wide resource defaults and worker count.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EngineOptions {
    /// Accounted memory per Isolate.
    pub memory_limit_bytes: usize,
    /// Work units per invocation.
    pub invocation_work_limit: u64,
    /// Worker threads; 0 means one per online CPU.
    pub worker_threads: u32,
}

impl Default for EngineOptions {
    fn default() -> Self {
        // SAFETY: a pure function returning a struct by value.
        let defaults = unsafe { sys::libbeam_engine_options_default() };
        EngineOptions {
            memory_limit_bytes: defaults.memory_limit_bytes,
            invocation_work_limit: defaults.invocation_work_limit,
            worker_threads: defaults.worker_threads,
        }
    }
}

type Settled = dyn Fn() + Send + Sync + 'static;

unsafe extern "C" fn settled_trampoline(context: *mut c_void) {
    // SAFETY: the context is the Box<Settled> that Engine::create leaked; it
    // outlives every callback (see Engine::drop).
    let callback = unsafe { &*(context as *const Box<Settled>) };
    // A panic must not unwind into C. The callback only wakes a thread, so a
    // failure to do so is the host's to notice.
    let _ = catch_unwind(AssertUnwindSafe(callback));
}

/// The ownership root: worker threads, the BIF catalog and every Isolate.
pub struct Engine {
    raw: NonNull<sys::libbeam_engine>,
    settled: Option<NonNull<Box<Settled>>>,
    shut_down: bool,
    _control: ControlThread,
}

impl Engine {
    /// Creates an Engine; the calling thread becomes its control thread.
    pub fn new(options: EngineOptions) -> Result<Engine, Error> {
        Engine::create(options, None)
    }

    /// Like [`Engine::new`], with a callback libbeam calls from a worker after
    /// calls settle or an Isolate finishes reclaiming. It must only wake the
    /// control thread: it can't call libbeam, and shouldn't block.
    pub fn with_settled(options: EngineOptions, settled: impl Fn() + Send + Sync + 'static) -> Result<Engine, Error> {
        Engine::create(options, Some(Box::new(settled)))
    }

    fn create(options: EngineOptions, settled: Option<Box<Settled>>) -> Result<Engine, Error> {
        // SAFETY: a pure function.
        let linked = unsafe { sys::libbeam_c_api_version() };
        if linked != sys::LIBBEAM_C_API_VERSION {
            return Err(Error {
                code: ErrorCode::Unsupported,
                message: format!(
                    "linked libbeam has C API version {linked}, these bindings expect {}",
                    sys::LIBBEAM_C_API_VERSION
                ),
            });
        }
        let settled = settled.map(|callback| {
            // SAFETY: Box::into_raw never returns NULL.
            unsafe { NonNull::new_unchecked(Box::into_raw(Box::new(callback))) }
        });
        // SAFETY: a pure function returning a struct by value.
        let mut raw_options = unsafe { sys::libbeam_engine_options_default() };
        raw_options.memory_limit_bytes = options.memory_limit_bytes;
        raw_options.invocation_work_limit = options.invocation_work_limit;
        raw_options.worker_threads = options.worker_threads;
        if let Some(context) = settled {
            raw_options.settled = Some(settled_trampoline);
            raw_options.settled_context = context.as_ptr().cast();
        }
        let mut raw = null_mut();
        // SAFETY: valid options and out pointer.
        let created = check(unsafe { sys::libbeam_engine_create(&raw_options, &mut raw) });
        match (created, NonNull::new(raw)) {
            (Ok(()), Some(raw)) => Ok(Engine { raw, settled, shut_down: false, _control: PhantomData }),
            (result, _) => {
                if let Some(context) = settled {
                    // SAFETY: no Engine exists to call it.
                    drop(unsafe { Box::from_raw(context.as_ptr()) });
                }
                Err(result.err().unwrap_or_else(|| Error {
                    code: ErrorCode::Internal,
                    message: "libbeam_engine_create returned no Engine".into(),
                }))
            }
        }
    }

    pub fn create_isolate(&self, options: &IsolateOptions) -> Result<Isolate, Error> {
        // SAFETY: a pure function returning a struct by value.
        let mut raw_options = unsafe { sys::libbeam_isolate_options_default() };
        if let Some(bytes) = options.memory_limit_bytes {
            raw_options.has_memory_limit = 1;
            raw_options.memory_limit_bytes = bytes;
        }
        if let Some(work) = options.invocation_work_limit {
            raw_options.has_invocation_work_limit = 1;
            raw_options.invocation_work_limit = work;
        }
        if let Some(clock) = options.virtual_time {
            raw_options.virtual_time = 1;
            raw_options.virtual_epoch_milliseconds = clock.epoch_milliseconds;
            raw_options.virtual_auto_advance = clock.auto_advance as i32;
        }
        let mut raw = null_mut();
        // SAFETY: a live Engine, valid options and out pointer.
        check(unsafe { sys::libbeam_isolate_create(self.raw.as_ptr(), &raw_options, &mut raw) })?;
        Ok(Isolate { raw: non_null(raw, "libbeam_isolate_create")?, _control: PhantomData })
    }

    /// Stops and joins the workers. Busy while any Isolate, call or
    /// reclamation handle is alive.
    pub fn shutdown(&mut self) -> Result<(), Error> {
        // SAFETY: a live Engine.
        check(unsafe { sys::libbeam_engine_shutdown(self.raw.as_ptr()) })?;
        self.shut_down = true;
        if let Some(context) = self.settled.take() {
            // SAFETY: shutdown joined every worker; nothing calls it any more.
            drop(unsafe { Box::from_raw(context.as_ptr()) });
        }
        Ok(())
    }
}

impl Drop for Engine {
    fn drop(&mut self) {
        // SAFETY: we own the handle.
        unsafe { sys::libbeam_engine_delete(self.raw.as_ptr()) };
        // An Engine dropped without a successful shutdown may still have
        // workers that call the settled callback, so its box stays allocated.
        let _ = self.settled.take();
    }
}

fn non_null<T>(raw: *mut T, function: &str) -> Result<NonNull<T>, Error> {
    NonNull::new(raw)
        .ok_or_else(|| Error { code: ErrorCode::Internal, message: format!("{function} succeeded without a handle") })
}

/// A virtual clock for an Isolate (tests): its system time starts at the
/// epoch, its monotonic time at zero, and both move only when told to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct VirtualTime {
    pub epoch_milliseconds: u64,
    /// Jump to the next timer whenever the Engine has nothing else to run.
    pub auto_advance: bool,
}

/// Per-Isolate overrides of the Engine's limits.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct IsolateOptions {
    pub memory_limit_bytes: Option<usize>,
    pub invocation_work_limit: Option<u64>,
    pub virtual_time: Option<VirtualTime>,
}

/// What to do with a module that has an `on_load` function.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum OnLoad {
    #[default]
    Reject,
    /// Publish it unavailable when its on_load only loads a denied NIF.
    DeferDeniedNif,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ResourceUsage {
    pub memory_limit_bytes: usize,
    pub invocation_work_limit: u64,
    pub memory_current: usize,
    pub memory_peak: usize,
    /// Closed Isolates take no more calls: stopped, or past a hard limit.
    pub closed: bool,
}

/// A private world: its own modules, processes, atoms and accounting.
pub struct Isolate {
    raw: NonNull<sys::libbeam_isolate>,
    _control: ControlThread,
}

fn name_parts(name: &str) -> (*const std::ffi::c_char, usize) {
    (name.as_ptr().cast(), name.len())
}

impl Isolate {
    /// Admits one exact-name module group atomically, before start.
    pub fn load_modules(&mut self, modules: &[&[u8]], on_load: OnLoad) -> Result<(), Error> {
        let views: Vec<sys::libbeam_bytes> =
            modules.iter().map(|module| sys::libbeam_bytes { data: module.as_ptr(), size: module.len() }).collect();
        let policy = match on_load {
            OnLoad::Reject => sys::LIBBEAM_ON_LOAD_REJECT,
            OnLoad::DeferDeniedNif => sys::LIBBEAM_ON_LOAD_DEFER_DENIED_NIF,
        };
        // SAFETY: the views borrow `modules`, which outlive the call; libbeam
        // copies what it keeps.
        check(unsafe { sys::libbeam_isolate_load_modules(self.raw.as_ptr(), views.as_ptr(), views.len(), policy) })
    }

    /// Publishes one of this Isolate's registered names to the Engine's other
    /// Isolates. Before start, once per name.
    pub fn expose(&mut self, name: &str) -> Result<(), Error> {
        let (data, size) = name_parts(name);
        // SAFETY: a live Isolate and a borrowed name.
        check(unsafe { sys::libbeam_isolate_expose(self.raw.as_ptr(), data, size) })
    }

    /// Makes `local` here name `exposed` in `target`. Before start.
    pub fn bind(&mut self, local: &str, target: &Isolate, exposed: &str) -> Result<(), Error> {
        let (local_data, local_size) = name_parts(local);
        let (exposed_data, exposed_size) = name_parts(exposed);
        // SAFETY: two live Isolates and borrowed names.
        check(unsafe {
            sys::libbeam_isolate_bind(
                self.raw.as_ptr(),
                local_data,
                local_size,
                target.raw.as_ptr(),
                exposed_data,
                exposed_size,
            )
        })
    }

    /// Moves a virtual clock forward. Real-time Isolates refuse.
    pub fn advance_time(&mut self, milliseconds: u64) -> Result<(), Error> {
        // SAFETY: a live Isolate.
        check(unsafe { sys::libbeam_isolate_advance_time(self.raw.as_ptr(), milliseconds) })
    }

    pub fn resource_usage(&mut self) -> Result<ResourceUsage, Error> {
        let mut usage = sys::libbeam_resource_usage::default();
        // SAFETY: a live Isolate and an out struct.
        check(unsafe { sys::libbeam_isolate_resource_usage(self.raw.as_ptr(), &mut usage) })?;
        Ok(ResourceUsage {
            memory_limit_bytes: usage.memory_limit_bytes,
            invocation_work_limit: usage.invocation_work_limit,
            memory_current: usage.memory_current,
            memory_peak: usage.memory_peak,
            closed: usage.closed != 0,
        })
    }

    /// The first invocation: enters the running state.
    pub fn start(&mut self, module: &str, function: &str, input: &[u8]) -> Result<Call, Error> {
        self.invoke(true, module, function, input)
    }

    /// Every later invocation.
    pub fn call(&mut self, module: &str, function: &str, input: &[u8]) -> Result<Call, Error> {
        self.invoke(false, module, function, input)
    }

    fn invoke(&mut self, starting: bool, module: &str, function: &str, input: &[u8]) -> Result<Call, Error> {
        let (module_data, module_size) = name_parts(module);
        let (function_data, function_size) = name_parts(function);
        let input_data = if input.is_empty() { null() } else { input.as_ptr() };
        let invoke = if starting { sys::libbeam_isolate_start } else { sys::libbeam_isolate_call };
        let mut raw = null_mut();
        // SAFETY: a live Isolate, borrowed names and input that libbeam copies.
        check(unsafe {
            invoke(
                self.raw.as_ptr(),
                module_data,
                module_size,
                function_data,
                function_size,
                input_data,
                input.len(),
                &mut raw,
            )
        })?;
        Ok(Call { raw: non_null(raw, "libbeam_isolate_call")?, _control: PhantomData })
    }

    /// Closes admission now and reclaims the whole Isolate in the background.
    pub fn stop(&mut self) -> Result<Reclamation, Error> {
        let mut raw = null_mut();
        // SAFETY: a live Isolate and an out pointer.
        check(unsafe { sys::libbeam_isolate_stop(self.raw.as_ptr(), &mut raw) })?;
        Ok(Reclamation { raw: non_null(raw, "libbeam_isolate_stop")?, _control: PhantomData })
    }
}

impl Drop for Isolate {
    fn drop(&mut self) {
        // SAFETY: we own the handle. Deleting closes and drains the Isolate.
        unsafe { sys::libbeam_isolate_delete(self.raw.as_ptr()) }
    }
}

/// One invocation. Dropping a pending call doesn't cancel it.
pub struct Call {
    raw: NonNull<sys::libbeam_call>,
    _control: ControlThread,
}

impl Call {
    /// `None` while the call runs; once it settles, always the same outcome.
    pub fn poll(&mut self) -> Option<Result<&[u8], Error>> {
        self.wait(Duration::ZERO)
    }

    /// Like [`Call::poll`], but sleeps up to `timeout` for the call to settle.
    pub fn wait(&mut self, timeout: Duration) -> Option<Result<&[u8], Error>> {
        let nanoseconds = u64::try_from(timeout.as_nanos()).unwrap_or(u64::MAX);
        // SAFETY: a live call.
        match check(unsafe { sys::libbeam_call_wait(self.raw.as_ptr(), nanoseconds) }) {
            Ok(()) => {
                let mut data = null();
                let mut size = 0;
                // SAFETY: a settled call; its result lives as long as the call,
                // and the slice borrows `self`.
                unsafe { sys::libbeam_call_result(self.raw.as_ptr(), &mut data, &mut size) };
                let result = if data.is_null() {
                    &[][..]
                } else {
                    // SAFETY: libbeam returned a non-null result buffer of `size` bytes owned by `self`.
                    unsafe { std::slice::from_raw_parts(data, size) }
                };
                Some(Ok(result))
            }
            Err(error) if error.code == ErrorCode::Timeout => None,
            Err(error) => Some(Err(error)),
        }
    }

    /// Asks a pending call to stop. It still settles, as cancelled.
    pub fn cancel(&mut self) -> Result<(), Error> {
        // SAFETY: a live call.
        check(unsafe { sys::libbeam_call_cancel(self.raw.as_ptr()) })
    }
}

impl Drop for Call {
    fn drop(&mut self) {
        // SAFETY: we own the handle.
        unsafe { sys::libbeam_call_delete(self.raw.as_ptr()) }
    }
}

/// A stopped Isolate on its way to being freed.
pub struct Reclamation {
    raw: NonNull<sys::libbeam_reclamation>,
    _control: ControlThread,
}

impl Reclamation {
    /// `None` until the Isolate is physically reclaimed.
    pub fn poll(&mut self) -> Option<Result<(), Error>> {
        self.wait(Duration::ZERO)
    }

    pub fn wait(&mut self, timeout: Duration) -> Option<Result<(), Error>> {
        let nanoseconds = u64::try_from(timeout.as_nanos()).unwrap_or(u64::MAX);
        // SAFETY: a live reclamation.
        match check(unsafe { sys::libbeam_reclamation_wait(self.raw.as_ptr(), nanoseconds) }) {
            Ok(()) => Some(Ok(())),
            Err(error) if error.code == ErrorCode::Timeout => None,
            Err(error) => Some(Err(error)),
        }
    }
}

impl Drop for Reclamation {
    fn drop(&mut self) {
        // SAFETY: we own the handle.
        unsafe { sys::libbeam_reclamation_delete(self.raw.as_ptr()) }
    }
}
