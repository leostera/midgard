/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * Native libraries through the C API (libbeam RFD0005): a host binds a guest's
 * NIF stub module to its own functions. Calls return and raise what the host
 * answers; a host that doesn't answer raises native_error; terms that aren't
 * data never reach the host; exports the library doesn't define, and Isolates
 * without the library, keep the denied-NIF behavior.
 */
#include <libbeam/libbeam.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            fprintf(stderr, "CHECK %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

static void ok(libbeam_error *error, const char *what)
{
    if (!error) return;
    fprintf(stderr, "%s failed: %s\n", what, libbeam_error_message(error, NULL));
    libbeam_error_delete(error);
    exit(1);
}

static libbeam_error_code code_of(libbeam_error *error)
{
    CHECK(error != NULL);
    libbeam_error_code code = libbeam_error_code_of(error);
    libbeam_error_delete(error);
    return code;
}

static unsigned char *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    CHECK(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    CHECK(length > 0);
    CHECK(fseek(file, 0, SEEK_SET) == 0);
    unsigned char *bytes = malloc((size_t)length);
    CHECK(bytes != NULL);
    CHECK(fread(bytes, 1, (size_t)length, file) == (size_t)length);
    fclose(file);
    *size = (size_t)length;
    return bytes;
}

typedef struct {
    int calls;
} Host;

/* Answers with its own argument list: echo(X) returns [X]. */
static libbeam_native_status echo(void *context, libbeam_native_call *call)
{
    Host *host = context;
    const uint8_t *args = NULL;
    size_t size = 0;
    libbeam_native_args(call, &args, &size);
    CHECK(args && size > 2 && args[0] == 131);
    ++host->calls;
    ok(libbeam_native_return(call, args, size), "echo's answer");
    /* One answer per call. */
    CHECK(code_of(libbeam_native_return(call, args, size)) == LIBBEAM_ERROR_INVALID_STATE);
    return LIBBEAM_NATIVE_RETURNED;
}

static libbeam_native_status fail(void *context, libbeam_native_call *call)
{
    static const uint8_t boom[] = {131, 119, 4, 'b', 'o', 'o', 'm'};
    const uint8_t *args = NULL;
    size_t size = 0;
    (void)context;
    libbeam_native_args(call, &args, &size);
    CHECK(size == 2 && args[0] == 131 && args[1] == 106); /* [] */
    ok(libbeam_native_raise(call, boom, sizeof boom), "fail's answer");
    return LIBBEAM_NATIVE_RAISED;
}

static libbeam_native_status silent(void *context, libbeam_native_call *call)
{
    (void)context;
    (void)call;
    return LIBBEAM_NATIVE_RETURNED;
}

static libbeam_native_status fresh(void *context, libbeam_native_call *call)
{
    static const uint8_t atom[] = {131, 119, 14, 'n', 'e', 'v', 'e', 'r', '_', 's', 'e', 'e', 'n', '_', 'y', 'e', 't'};
    (void)context;
    ok(libbeam_native_return(call, atom, sizeof atom), "fresh's answer");
    return LIBBEAM_NATIVE_RETURNED;
}

static const libbeam_native_function functions[] = {
    {"echo", 1, echo}, {"fail", 0, fail}, {"silent", 0, silent}, {"fresh", 0, fresh}};

/* Calls native_caller:function/1 and checks the binary it returns. */
static void expect(libbeam_isolate *isolate, int start, const char *function, const char *answer)
{
    libbeam_call *call = NULL;
    libbeam_error *error = start
        ? libbeam_isolate_start(isolate, "native_caller", 13, function, strlen(function), (const uint8_t *)"", 0, &call)
        : libbeam_isolate_call(isolate, "native_caller", 13, function, strlen(function), (const uint8_t *)"", 0, &call);
    ok(error, function);
    ok(libbeam_call_wait(call, 10ull * 1000 * 1000 * 1000), function);
    const uint8_t *data = NULL;
    size_t size = 0;
    libbeam_call_result(call, &data, &size);
    if (size != strlen(answer) || memcmp(data, answer, size)) {
        fprintf(stderr, "%s answered %.*s, not %s\n", function, (int)size, (const char *)data, answer);
        exit(1);
    }
    libbeam_call_delete(call);
}

static libbeam_error_code fails_with(libbeam_isolate *isolate, int start, const char *function)
{
    libbeam_call *call = NULL;
    libbeam_error *error = start
        ? libbeam_isolate_start(isolate, "native_caller", 13, function, strlen(function), (const uint8_t *)"", 0, &call)
        : libbeam_isolate_call(isolate, "native_caller", 13, function, strlen(function), (const uint8_t *)"", 0, &call);
    ok(error, function);
    libbeam_error_code code = code_of(libbeam_call_wait(call, 10ull * 1000 * 1000 * 1000));
    libbeam_call_delete(call);
    return code;
}

static void stop(libbeam_isolate *isolate)
{
    libbeam_reclamation *reclamation = NULL;
    ok(libbeam_isolate_stop(isolate, &reclamation), "stop");
    ok(libbeam_reclamation_wait(reclamation, 10ull * 1000 * 1000 * 1000), "reclamation");
    libbeam_reclamation_delete(reclamation);
    libbeam_isolate_delete(isolate);
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    size_t stub_size = 0, caller_size = 0;
    unsigned char *stub = read_file(argv[1], &stub_size);
    unsigned char *caller = read_file(argv[2], &caller_size);
    const libbeam_bytes modules[] = {{stub, stub_size}, {caller, caller_size}};

    libbeam_engine_options options = libbeam_engine_options_default();
    options.worker_threads = 2;
    libbeam_engine *engine = NULL;
    ok(libbeam_engine_create(&options, &engine), "engine");

    Host host = {0};
    libbeam_native_library library = {"native_host", "native_stub", functions, 4, &host};
    libbeam_isolate *isolate = NULL;
    ok(libbeam_isolate_create(engine, NULL, &isolate), "isolate");

    /* A library needs names and bodies, and one per module. */
    libbeam_native_library nameless = library;
    nameless.module = NULL;
    CHECK(code_of(libbeam_isolate_add_natives(isolate, &nameless)) == LIBBEAM_ERROR_INVALID_ARGUMENT);
    const libbeam_native_function twice[] = {{"echo", 1, echo}, {"echo", 1, echo}};
    libbeam_native_library duplicated = {"native_host", "native_stub", twice, 2, &host};
    CHECK(code_of(libbeam_isolate_add_natives(isolate, &duplicated)) == LIBBEAM_ERROR_INVALID_ARGUMENT);
    ok(libbeam_isolate_add_natives(isolate, &library), "add natives");
    CHECK(code_of(libbeam_isolate_add_natives(isolate, &library)) == LIBBEAM_ERROR_INVALID_STATE);

    /* The stub binds even though on_load would be rejected: it never runs. */
    ok(libbeam_isolate_load_modules(isolate, modules, 2, LIBBEAM_ON_LOAD_REJECT), "load");

    expect(isolate, 1, "echo", "echoed");
    CHECK(host.calls == 1);
    expect(isolate, 0, "raise", "raised");
    expect(isolate, 0, "silent", "native_error");
    expect(isolate, 0, "refused", "badarg");
    CHECK(host.calls == 1); /* a pid never reached the host */
    expect(isolate, 0, "fresh", "fresh");
    expect(isolate, 0, "together", "together");
    CHECK(host.calls == 9);
    /* An export the library doesn't define stays a denied NIF. */
    CHECK(fails_with(isolate, 0, "unbound") == LIBBEAM_ERROR_CAPABILITY_DENIED);
    /* Too late once started. */
    libbeam_native_library other = {"other_host", "other_stub", functions, 4, &host};
    CHECK(code_of(libbeam_isolate_add_natives(isolate, &other)) == LIBBEAM_ERROR_INVALID_STATE);
    stop(isolate);

    /* Without the library, the same stub is a denied NIF module, as before. */
    libbeam_isolate *plain = NULL;
    ok(libbeam_isolate_create(engine, NULL, &plain), "plain isolate");
    CHECK(code_of(libbeam_isolate_load_modules(plain, modules, 2, LIBBEAM_ON_LOAD_REJECT)) == LIBBEAM_ERROR_UNSUPPORTED);
    ok(libbeam_isolate_load_modules(plain, modules, 2, LIBBEAM_ON_LOAD_DEFER_DENIED_NIF), "deferred load");
    CHECK(fails_with(plain, 1, "echo") == LIBBEAM_ERROR_CAPABILITY_DENIED);
    CHECK(host.calls == 9);
    stop(plain);

    ok(libbeam_engine_shutdown(engine), "shutdown");
    libbeam_engine_delete(engine);
    free(stub);
    free(caller);
    printf("c_api_native_test: ok\n");
    return 0;
}
