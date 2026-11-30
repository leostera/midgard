//! libbeam, built from source by `build.rs` (RFD0009), and raw bindings to
//! its C API, `include/libbeam/libbeam.h` (libbeam RFD0004). Written by hand
//! against `LIBBEAM_C_API_VERSION` 1; the safe wrapper is the `libbeam` crate. Every function except the `libbeam_error_*`
//! ones must be called on the Engine's control thread.
#![allow(non_camel_case_types)]

use std::ffi::{c_char, c_int, c_uint, c_void};

// libbeam's core compresses with zlib; linking this crate links it.
use libz_sys as _;

/// The header version these declarations were written against.
pub const LIBBEAM_C_API_VERSION: u32 = 1;

#[repr(C)]
pub struct libbeam_engine {
    _private: [u8; 0],
}
#[repr(C)]
pub struct libbeam_isolate {
    _private: [u8; 0],
}
#[repr(C)]
pub struct libbeam_call {
    _private: [u8; 0],
}
#[repr(C)]
pub struct libbeam_reclamation {
    _private: [u8; 0],
}
#[repr(C)]
pub struct libbeam_error {
    _private: [u8; 0],
}

/// `libbeam_error_code`: `libbeam::ErrorCode`, numbered from 1.
pub type libbeam_error_code = c_int;
pub const LIBBEAM_ERROR_NOT_IMPLEMENTED: libbeam_error_code = 1;
pub const LIBBEAM_ERROR_INVALID_ARGUMENT: libbeam_error_code = 2;
pub const LIBBEAM_ERROR_INVALID_BEAM: libbeam_error_code = 3;
pub const LIBBEAM_ERROR_UNSUPPORTED: libbeam_error_code = 4;
pub const LIBBEAM_ERROR_INVALID_STATE: libbeam_error_code = 5;
pub const LIBBEAM_ERROR_FULL: libbeam_error_code = 6;
pub const LIBBEAM_ERROR_LIMIT: libbeam_error_code = 7;
pub const LIBBEAM_ERROR_CLOSED: libbeam_error_code = 8;
pub const LIBBEAM_ERROR_CANCELLED: libbeam_error_code = 9;
pub const LIBBEAM_ERROR_EXCEPTION: libbeam_error_code = 10;
pub const LIBBEAM_ERROR_TIMEOUT: libbeam_error_code = 11;
pub const LIBBEAM_ERROR_BUSY: libbeam_error_code = 12;
pub const LIBBEAM_ERROR_INTERNAL: libbeam_error_code = 13;
pub const LIBBEAM_ERROR_MEMORY_LIMIT: libbeam_error_code = 14;
pub const LIBBEAM_ERROR_WORK_LIMIT: libbeam_error_code = 15;
pub const LIBBEAM_ERROR_CAPABILITY_DENIED: libbeam_error_code = 16;

pub type libbeam_settled_callback = Option<unsafe extern "C" fn(context: *mut c_void)>;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct libbeam_engine_options {
    pub memory_limit_bytes: usize,
    pub invocation_work_limit: u64,
    pub worker_threads: c_uint,
    pub settled: libbeam_settled_callback,
    pub settled_context: *mut c_void,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct libbeam_isolate_options {
    pub has_memory_limit: c_int,
    pub memory_limit_bytes: usize,
    pub has_invocation_work_limit: c_int,
    pub invocation_work_limit: u64,
    pub virtual_time: c_int,
    pub virtual_epoch_milliseconds: u64,
    pub virtual_auto_advance: c_int,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct libbeam_bytes {
    pub data: *const u8,
    pub size: usize,
}

pub type libbeam_on_load_policy = c_int;
pub const LIBBEAM_ON_LOAD_REJECT: libbeam_on_load_policy = 0;
pub const LIBBEAM_ON_LOAD_DEFER_DENIED_NIF: libbeam_on_load_policy = 1;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct libbeam_resource_usage {
    pub memory_limit_bytes: usize,
    pub invocation_work_limit: u64,
    pub memory_current: usize,
    pub memory_peak: usize,
    pub closed: c_int,
}

unsafe extern "C" {
    pub fn libbeam_c_api_version() -> u32;

    pub fn libbeam_error_code_of(error: *const libbeam_error) -> libbeam_error_code;
    pub fn libbeam_error_message(error: *const libbeam_error, size: *mut usize) -> *const c_char;
    pub fn libbeam_error_delete(error: *mut libbeam_error);

    pub fn libbeam_engine_options_default() -> libbeam_engine_options;
    pub fn libbeam_engine_create(
        options: *const libbeam_engine_options,
        out: *mut *mut libbeam_engine,
    ) -> *mut libbeam_error;
    pub fn libbeam_engine_shutdown(engine: *mut libbeam_engine) -> *mut libbeam_error;
    pub fn libbeam_engine_delete(engine: *mut libbeam_engine);

    pub fn libbeam_isolate_options_default() -> libbeam_isolate_options;
    pub fn libbeam_isolate_create(
        engine: *mut libbeam_engine,
        options: *const libbeam_isolate_options,
        out: *mut *mut libbeam_isolate,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_delete(isolate: *mut libbeam_isolate);
    pub fn libbeam_isolate_load_modules(
        isolate: *mut libbeam_isolate,
        modules: *const libbeam_bytes,
        count: usize,
        policy: libbeam_on_load_policy,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_expose(
        isolate: *mut libbeam_isolate,
        name: *const c_char,
        name_size: usize,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_bind(
        isolate: *mut libbeam_isolate,
        local: *const c_char,
        local_size: usize,
        target: *const libbeam_isolate,
        exposed: *const c_char,
        exposed_size: usize,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_advance_time(isolate: *mut libbeam_isolate, milliseconds: u64) -> *mut libbeam_error;
    pub fn libbeam_isolate_resource_usage(
        isolate: *mut libbeam_isolate,
        out: *mut libbeam_resource_usage,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_start(
        isolate: *mut libbeam_isolate,
        module: *const c_char,
        module_size: usize,
        function: *const c_char,
        function_size: usize,
        input: *const u8,
        input_size: usize,
        out: *mut *mut libbeam_call,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_call(
        isolate: *mut libbeam_isolate,
        module: *const c_char,
        module_size: usize,
        function: *const c_char,
        function_size: usize,
        input: *const u8,
        input_size: usize,
        out: *mut *mut libbeam_call,
    ) -> *mut libbeam_error;
    pub fn libbeam_isolate_stop(
        isolate: *mut libbeam_isolate,
        out: *mut *mut libbeam_reclamation,
    ) -> *mut libbeam_error;

    pub fn libbeam_call_wait(call: *mut libbeam_call, timeout_ns: u64) -> *mut libbeam_error;
    pub fn libbeam_call_result(call: *const libbeam_call, data: *mut *const u8, size: *mut usize);
    pub fn libbeam_call_cancel(call: *mut libbeam_call) -> *mut libbeam_error;
    pub fn libbeam_call_delete(call: *mut libbeam_call);

    pub fn libbeam_reclamation_wait(reclamation: *mut libbeam_reclamation, timeout_ns: u64) -> *mut libbeam_error;
    pub fn libbeam_reclamation_delete(reclamation: *mut libbeam_reclamation);
}
