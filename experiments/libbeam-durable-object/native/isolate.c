/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * What the Durable Object sees of libbeam: one Engine and one Isolate per
 * WebAssembly instance. md_boot loads a midgard shipment (the bytes `midgard
 * deploy` uploads); md_call invokes the Isolate with one input binary, and
 * md_wait waits for the binary it returns. Functions return 0 or a
 * libbeam_error_code, with the last error's message in md_error().
 *
 * libbeam is built host-driven here (BEAM_HOST_DRIVEN): it has no threads,
 * and md_wait runs the Isolate on the caller's thread, every process in it,
 * not just the call's. libbeam admits 64 calls at once per Isolate.
 */
#include <libbeam/libbeam.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#define EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define EXPORT
#endif

static libbeam_engine *engine;
static libbeam_isolate *isolate;
static int started;
static char message[1024];

static int record(libbeam_error *error)
{
    if (!error) return 0;
    size_t size = 0;
    const char *text = libbeam_error_message(error, &size);
    if (size >= sizeof message) size = sizeof message - 1;
    memcpy(message, text, size);
    message[size] = 0;
    int code = libbeam_error_code_of(error);
    libbeam_error_delete(error);
    return code;
}

static int refuse(const char *why)
{
    snprintf(message, sizeof message, "%s", why);
    return LIBBEAM_ERROR_INVALID_ARGUMENT;
}

static uint32_t be(const uint8_t *p, int bytes)
{
    uint32_t value = 0;
    for (int i = 0; i < bytes; ++i) value = value << 8 | p[i];
    return value;
}

/* The platform the Isolate's guest reaches through midgard_sqlite, a NIF stub
 * module libbeam binds to these functions (libbeam RFD0005). Each forwards
 * its arguments, external term format, to the JavaScript host, which answers
 * with md_answer before it returns. */
static const uint8_t *answer;
static size_t answer_size;
static int answer_raised;

/* The host's answer to the native call in progress: bytes from md_alloc,
 * which the call frees once libbeam has copied them. */
EXPORT void md_answer(const uint8_t *bytes, size_t size, int raised)
{
    answer = bytes;
    answer_size = size;
    answer_raised = raised;
}

#if defined(__EMSCRIPTEN__)
EM_JS(void, md_native, (const char *name, const uint8_t *args, size_t size), {
    Module["nativeCall"](UTF8ToString(Number(name)), Number(args), Number(size));
});
#else
/* Native builds (scripts/native.sh) have no platform. */
static void md_native(const char *name, const uint8_t *args, size_t size)
{
    static const uint8_t unavailable[] = {131, 119, 11, 'u', 'n', 'a', 'v', 'a', 'i', 'l', 'a', 'b', 'l', 'e'};
    (void)name; (void)args; (void)size;
    uint8_t *copy = malloc(sizeof unavailable);
    if (copy) memcpy(copy, unavailable, sizeof unavailable);
    md_answer(copy, copy ? sizeof unavailable : 0, 1);
}
#endif

static libbeam_native_status forward(const char *name, libbeam_native_call *call)
{
    const uint8_t *args = NULL;
    size_t size = 0;
    libbeam_native_args(call, &args, &size);
    answer = NULL;
    answer_size = 0;
    answer_raised = 0;
    md_native(name, args, size);
    if (!answer) return LIBBEAM_NATIVE_RETURNED; /* unanswered: the guest raises native_error */
    int raised = answer_raised;
    libbeam_error *error = raised ? libbeam_native_raise(call, answer, answer_size)
                                  : libbeam_native_return(call, answer, answer_size);
    free((void *)answer);
    answer = NULL;
    libbeam_error_delete(error);
    return raised ? LIBBEAM_NATIVE_RAISED : LIBBEAM_NATIVE_RETURNED;
}

static libbeam_native_status query_2(void *context, libbeam_native_call *call)
{
    (void)context;
    return forward("query/2", call);
}
static libbeam_native_status query_3(void *context, libbeam_native_call *call)
{
    (void)context;
    return forward("query/3", call);
}
static libbeam_native_status transaction_1(void *context, libbeam_native_call *call)
{
    (void)context;
    return forward("transaction/1", call);
}

static const libbeam_native_function sqlite_functions[] = {
    {"query", 2, query_2}, {"query", 3, query_3}, {"transaction", 1, transaction_1}};
static const libbeam_native_library sqlite_library = {"midgard_platform", "midgard_sqlite", sqlite_functions, 3, NULL};

EXPORT void *md_alloc(size_t size) { return malloc(size ? size : 1); }
EXPORT void md_free(void *pointer) { free(pointer); }
EXPORT const char *md_error(void) { return message; }

/* The shipment format: "MIDGARD-SHIPMENT-1\n", u32 manifest size, u16 module
 * count, the manifest, then per module u16 name size, u32 BEAM size, name
 * and BEAM, all big-endian. The BEAM bytes are copied by the load. */
EXPORT int md_boot(const uint8_t *shipment, size_t size, size_t memory_limit_bytes, uint64_t work_limit)
{
    static const char magic[] = "MIDGARD-SHIPMENT-1\n";
    const size_t magic_size = sizeof magic - 1;
    if (engine) return refuse("already booted");
    if (size < magic_size + 6 || memcmp(shipment, magic, magic_size)) return refuse("not a midgard shipment");
    const uint8_t *p = shipment + magic_size, *end = shipment + size;
    uint32_t manifest = be(p, 4);
    uint32_t count = be(p + 4, 2);
    p += 6;
    if ((size_t)(end - p) < manifest) return refuse("truncated manifest");
    p += manifest;
    libbeam_bytes *modules = calloc(count ? count : 1, sizeof *modules);
    if (!modules) return refuse("out of memory");
    for (uint32_t i = 0; i < count; ++i) {
        if (end - p < 6) { free(modules); return refuse("truncated module header"); }
        uint32_t name = be(p, 2), beam = be(p + 2, 4);
        p += 6;
        if ((size_t)(end - p) < (size_t)name + beam) { free(modules); return refuse("truncated module"); }
        modules[i] = (libbeam_bytes){p + name, beam};
        p += name + beam;
    }
    if (p != end) { free(modules); return refuse("bytes after the last module"); }

    libbeam_engine_options options = libbeam_engine_options_default();
    if (memory_limit_bytes) options.memory_limit_bytes = memory_limit_bytes;
    if (work_limit) options.invocation_work_limit = work_limit;
    options.worker_threads = 1;
    int code = record(libbeam_engine_create(&options, &engine));
    if (!code) code = record(libbeam_isolate_create(engine, NULL, &isolate));
    if (!code) code = record(libbeam_isolate_add_natives(isolate, &sqlite_library));
    if (!code) code = record(libbeam_isolate_load_modules(isolate, modules, count, LIBBEAM_ON_LOAD_DEFER_DENIED_NIF));
    free(modules);
    return code;
}

/* md_wait's answer while nothing can run before a timer is due: time has to
 * pass (md_next_timer() at most), or the host has to act, for the call to get
 * further. Time doesn't pass while a Worker runs code: the host steps out. */
#define MD_PENDING 1000

static int last_code;

/* A new call, or NULL with md_code() and md_error() saying why. The first
 * call starts the Isolate; later ones call into it. Nothing runs until a wait. */
EXPORT libbeam_call *md_call(const char *module, size_t module_size, const char *function, size_t function_size,
                             const uint8_t *input, size_t input_size)
{
    libbeam_call *call = NULL;
    if (!isolate) { last_code = refuse("not booted"); return NULL; }
    libbeam_error *error = started
        ? libbeam_isolate_call(isolate, module, module_size, function, function_size, input, input_size, &call)
        : libbeam_isolate_start(isolate, module, module_size, function, function_size, input, input_size, &call);
    last_code = record(error);
    if (last_code) return NULL;
    started = 1;
    return call;
}

/* Why md_call last returned NULL. */
EXPORT int md_code(void) { return last_code; }

/* Runs the Isolate until the call settles or nothing can run: 0 once it
 * returned a binary, MD_PENDING, or the libbeam_error_code it failed with. */
EXPORT int md_wait(libbeam_call *call)
{
    int code = record(libbeam_call_wait(call, UINT64_MAX));
    return code == LIBBEAM_ERROR_TIMEOUT ? MD_PENDING : code;
}

/* Nanoseconds until the earliest timer is due: 0 once it is, UINT64_MAX when
 * nothing waits on one. */
EXPORT uint64_t md_next_timer(void) { return libbeam_engine_next_timer(engine); }

/* Gives up on a pending call; why goes into md_error(). */
EXPORT int md_cancel(libbeam_call *call, const char *why)
{
    int code = record(libbeam_call_cancel(call));
    snprintf(message, sizeof message, "%s", why);
    return code;
}

/* The binary a settled call returned, until md_release. */
EXPORT const uint8_t *md_result(libbeam_call *call)
{
    const uint8_t *data = NULL; size_t size = 0;
    libbeam_call_result(call, &data, &size);
    return data;
}

EXPORT size_t md_result_size(libbeam_call *call)
{
    const uint8_t *data = NULL; size_t size = 0;
    libbeam_call_result(call, &data, &size);
    return size;
}

EXPORT void md_release(libbeam_call *call) { libbeam_call_delete(call); }

/* Bytes the Isolate holds now, and at most so far. */
EXPORT size_t md_memory(int peak)
{
    libbeam_resource_usage usage;
    if (!isolate || record(libbeam_isolate_resource_usage(isolate, &usage))) return 0;
    return peak ? usage.memory_peak : usage.memory_current;
}
