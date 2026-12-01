/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * The C API (RFD0004). Each function is the C++ function of the same name in
 * <libbeam/engine.hpp>, with the same checks, limits and diagnostics; read the
 * comments there for what an operation does. This header says how the C side
 * passes values, owns memory and reports errors.
 *
 * EXPERIMENTAL, like the C++ API: no stable ABI. LIBBEAM_C_API_VERSION changes
 * whenever this header does incompatibly.
 *
 * Threads: every function except the libbeam_error_* functions belongs to the
 * Engine's control thread, the thread that created it. Called from another
 * thread, a function returns LIBBEAM_ERROR_INVALID_STATE. Delete handles on
 * the control thread too.
 *
 * Errors: a function that can fail returns a libbeam_error *, NULL on success.
 * The caller owns an error and deletes it with libbeam_error_delete. On
 * failure, output handles are set to NULL.
 *
 * Bytes: names and payloads are pointer and size pairs, copied before the
 * function returns. Nothing is NUL-terminated except error messages.
 *
 * Timeouts are relative nanoseconds: 0 polls, UINT64_MAX waits forever.
 */
#ifndef LIBBEAM_LIBBEAM_H
#define LIBBEAM_LIBBEAM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIBBEAM_C_API_VERSION 1

/* LIBBEAM_C_API_VERSION as the linked library was built, so bindings written
 * against one header can refuse a library built from another. */
uint32_t libbeam_c_api_version(void);

typedef struct libbeam_engine libbeam_engine;
typedef struct libbeam_isolate libbeam_isolate;
typedef struct libbeam_call libbeam_call;
typedef struct libbeam_reclamation libbeam_reclamation;
typedef struct libbeam_error libbeam_error;

/* libbeam::ErrorCode, numbered from 1. */
typedef enum libbeam_error_code {
    LIBBEAM_ERROR_NOT_IMPLEMENTED = 1,
    LIBBEAM_ERROR_INVALID_ARGUMENT = 2,
    LIBBEAM_ERROR_INVALID_BEAM = 3,
    LIBBEAM_ERROR_UNSUPPORTED = 4,
    LIBBEAM_ERROR_INVALID_STATE = 5,
    LIBBEAM_ERROR_FULL = 6,
    LIBBEAM_ERROR_LIMIT = 7,
    LIBBEAM_ERROR_CLOSED = 8,
    LIBBEAM_ERROR_CANCELLED = 9,
    LIBBEAM_ERROR_EXCEPTION = 10,
    LIBBEAM_ERROR_TIMEOUT = 11,
    LIBBEAM_ERROR_BUSY = 12,
    LIBBEAM_ERROR_INTERNAL = 13,
    LIBBEAM_ERROR_MEMORY_LIMIT = 14,
    LIBBEAM_ERROR_WORK_LIMIT = 15,
    LIBBEAM_ERROR_CAPABILITY_DENIED = 16
} libbeam_error_code;

libbeam_error_code libbeam_error_code_of(const libbeam_error *error);
/* A bounded diagnostic, valid until the error is deleted. NUL-terminated;
 * size, when not NULL, receives its length without the NUL. */
const char *libbeam_error_message(const libbeam_error *error, size_t *size);
/* Accepts NULL. When libbeam can't allocate an error, it returns a static
 * LIBBEAM_ERROR_LIMIT one, which this ignores. */
void libbeam_error_delete(libbeam_error *error);

/* --- Engines ------------------------------------------------------------- */

/* Called after one or more calls settle or an Isolate's reclamation completes
 * on a worker. It runs on that worker, outside every libbeam lock. Calls
 * coalesce and may be spurious, but none is lost: after each one, poll every
 * handle the host waits on (timeout 0). What settles inside the host's own
 * libbeam calls (a cancel that finishes a call, a stop that reclaims at once,
 * deleting an Isolate with calls in flight) isn't announced, so poll after
 * those before sleeping. It must not call libbeam or block: wake the host's
 * event loop and return. */
typedef void (*libbeam_settled_callback)(void *context);

typedef struct libbeam_engine_options {
    size_t memory_limit_bytes;      /* per Isolate; positive */
    uint64_t invocation_work_limit; /* per invocation; positive */
    unsigned worker_threads;        /* 0: one per online CPU; at most 256 */
    libbeam_settled_callback settled;  /* optional */
    void *settled_context;          /* valid until shutdown succeeds */
} libbeam_engine_options;

/* The C++ defaults: 256 MiB, 10 million work units, a worker per CPU. */
libbeam_engine_options libbeam_engine_options_default(void);

/* options may be NULL for the defaults. The calling thread becomes the
 * Engine's control thread. */
libbeam_error *libbeam_engine_create(const libbeam_engine_options *options, libbeam_engine **out);
/* Busy, at once, while any Isolate, call or reclamation handle is alive.
 * Success stops and joins the workers; the Engine handle stays until deleted. */
libbeam_error *libbeam_engine_shutdown(libbeam_engine *engine);
/* Nanoseconds until the earliest timer an Isolate waits on: 0 once one is due,
 * UINT64_MAX while none waits or for NULL. A host that runs the Engine on its
 * own thread (BEAM_HOST_DRIVEN) lets that much time pass after a call's wait
 * ends in LIBBEAM_ERROR_TIMEOUT, then waits on the call again. */
uint64_t libbeam_engine_next_timer(libbeam_engine *engine);
void libbeam_engine_delete(libbeam_engine *engine);

/* --- Isolates ------------------------------------------------------------ */

typedef struct libbeam_isolate_options {
    int has_memory_limit;
    size_t memory_limit_bytes;
    int has_invocation_work_limit;
    uint64_t invocation_work_limit;
    int virtual_time;                     /* opt into a virtual clock */
    uint64_t virtual_epoch_milliseconds;  /* its Unix epoch */
    int virtual_auto_advance;
} libbeam_isolate_options;

/* No overrides, real time. */
libbeam_isolate_options libbeam_isolate_options_default(void);

/* options may be NULL for the defaults. */
libbeam_error *libbeam_isolate_create(libbeam_engine *engine, const libbeam_isolate_options *options,
                                      libbeam_isolate **out);
void libbeam_isolate_delete(libbeam_isolate *isolate);

typedef struct libbeam_bytes {
    const uint8_t *data;
    size_t size;
} libbeam_bytes;

typedef enum libbeam_on_load_policy {
    LIBBEAM_ON_LOAD_REJECT = 0,
    LIBBEAM_ON_LOAD_DEFER_DENIED_NIF = 1
} libbeam_on_load_policy;

/* Admits one exact-name module group atomically, before start. */
libbeam_error *libbeam_isolate_load_modules(libbeam_isolate *isolate, const libbeam_bytes *modules, size_t count,
                                            libbeam_on_load_policy policy);
libbeam_error *libbeam_isolate_expose(libbeam_isolate *isolate, const char *name, size_t name_size);
libbeam_error *libbeam_isolate_bind(libbeam_isolate *isolate, const char *local, size_t local_size,
                                    const libbeam_isolate *target, const char *exposed, size_t exposed_size);
libbeam_error *libbeam_isolate_advance_time(libbeam_isolate *isolate, uint64_t milliseconds);

/* Native libraries (libbeam RFD0005): functions the host implements for one
 * stub module. Guest code still can't load native code. A module whose
 * on_load loads a NIF, and which a library added to its Isolate names, is
 * bound at load instead of running on_load: each export the library defines
 * calls the host's function, and the others stay unavailable, as if the NIF
 * were denied. A function gets its arguments as one list in external term
 * format and answers once, with libbeam_native_return or libbeam_native_raise
 * (which copy the term), then returns the matching status. A function that
 * doesn't answer raises {native_error, Name, Arity} in its caller. Terms hold
 * data only: a pid, reference, port or fun raises badarg before the host sees
 * it. Functions run on the thread running the Isolate, which nothing else runs
 * on meanwhile, and must not call libbeam or wait on the Isolate. */
typedef struct libbeam_native_call libbeam_native_call;
typedef enum libbeam_native_status {
    LIBBEAM_NATIVE_RETURNED = 0,
    LIBBEAM_NATIVE_RAISED = 1
} libbeam_native_status;
typedef libbeam_native_status (*libbeam_native_fn)(void *context, libbeam_native_call *call);
typedef struct libbeam_native_function {
    const char *name;
    unsigned arity;
    libbeam_native_fn fn;
} libbeam_native_function;
typedef struct libbeam_native_library {
    const char *name;   /* what load_nif names */
    const char *module; /* the one module it binds */
    const libbeam_native_function *functions;
    size_t function_count;
    void *context;      /* passed to every function; valid while the Isolate lives */
} libbeam_native_library;

/* Before the library's module loads, and before start. libbeam copies the
 * definition. */
libbeam_error *libbeam_isolate_add_natives(libbeam_isolate *isolate, const libbeam_native_library *library);
void libbeam_native_args(const libbeam_native_call *call, const uint8_t **etf, size_t *size);
libbeam_error *libbeam_native_return(libbeam_native_call *call, const uint8_t *etf, size_t size);
libbeam_error *libbeam_native_raise(libbeam_native_call *call, const uint8_t *etf, size_t size);

typedef struct libbeam_resource_usage {
    size_t memory_limit_bytes;
    uint64_t invocation_work_limit;
    size_t memory_current;
    size_t memory_peak;
    int closed;
} libbeam_resource_usage;

libbeam_error *libbeam_isolate_resource_usage(libbeam_isolate *isolate, libbeam_resource_usage *out);

/* start enters the running state with the first invocation; call makes the
 * later ones. Both invoke a binary arity-one function. */
libbeam_error *libbeam_isolate_start(libbeam_isolate *isolate, const char *module, size_t module_size,
                                     const char *function, size_t function_size, const uint8_t *input,
                                     size_t input_size, libbeam_call **out);
libbeam_error *libbeam_isolate_call(libbeam_isolate *isolate, const char *module, size_t module_size,
                                    const char *function, size_t function_size, const uint8_t *input,
                                    size_t input_size, libbeam_call **out);

/* Closes admission at once and reclaims the whole Isolate in the background. */
libbeam_error *libbeam_isolate_stop(libbeam_isolate *isolate, libbeam_reclamation **out);

/* --- Calls and reclamations ---------------------------------------------- */

/* NULL when the call returned a binary: libbeam_call_result then borrows it.
 * LIBBEAM_ERROR_TIMEOUT while it hasn't settled; wait again later. Once it
 * has settled, every wait gives the same outcome. */
libbeam_error *libbeam_call_wait(libbeam_call *call, uint64_t timeout_ns);
/* The binary a successful call returned, valid until the call is deleted.
 * Before success, data is NULL and size 0. */
void libbeam_call_result(const libbeam_call *call, const uint8_t **data, size_t *size);
libbeam_error *libbeam_call_cancel(libbeam_call *call);
/* Deleting a pending call doesn't cancel it. */
void libbeam_call_delete(libbeam_call *call);

/* NULL once the Isolate is physically reclaimed, LIBBEAM_ERROR_TIMEOUT before.
 * Once reclaimed, every wait returns NULL. */
libbeam_error *libbeam_reclamation_wait(libbeam_reclamation *reclamation, uint64_t timeout_ns);
void libbeam_reclamation_delete(libbeam_reclamation *reclamation);

#ifdef __cplusplus
}
#endif

#endif
