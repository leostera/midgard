/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * The C API (RFD0004), driven from C: handles, errors, calls, names, virtual
 * time, reclamation, shutdown and the control-thread rule. The host here only
 * learns that a call finished from the settled callback: it sleeps on its own
 * condition variable and polls with a zero timeout when woken, so a lost
 * notification fails the test instead of being papered over by a timed wait.
 */
#if !defined(_WIN32)
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <libbeam/libbeam.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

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
/* The error's code, checking that the message isn't empty, then deletes it. */
static libbeam_error_code failed(libbeam_error *error)
{
    CHECK(error != NULL);
    size_t size = 0;
    const char *message = libbeam_error_message(error, &size);
    CHECK(message && size == strlen(message) && size > 0);
    libbeam_error_code code = libbeam_error_code_of(error);
    libbeam_error_delete(error);
    return code;
}
static int message_contains(libbeam_error *error, const char *needle)
{
    int found = strstr(libbeam_error_message(error, NULL), needle) != NULL;
    libbeam_error_delete(error);
    return found;
}

static unsigned char *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    CHECK(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    CHECK(length > 0 && fseek(file, 0, SEEK_SET) == 0);
    unsigned char *bytes = malloc((size_t)length);
    CHECK(bytes && fread(bytes, 1, (size_t)length, file) == (size_t)length);
    fclose(file);
    *size = (size_t)length;
    return bytes;
}

/* --- A host that sleeps on its own condition variable. -------------------- */
typedef struct {
#if defined(_WIN32)
    SRWLOCK lock;
    CONDITION_VARIABLE woken;
#else
    pthread_mutex_t lock;
    pthread_cond_t woken;
#endif
    unsigned notifications;
} Host;

static void host_init(Host *host)
{
    host->notifications = 0;
#if defined(_WIN32)
    InitializeSRWLock(&host->lock);
    InitializeConditionVariable(&host->woken);
#else
    CHECK(pthread_mutex_init(&host->lock, NULL) == 0);
    CHECK(pthread_cond_init(&host->woken, NULL) == 0);
#endif
}
static void host_lock(Host *host)
{
#if defined(_WIN32)
    AcquireSRWLockExclusive(&host->lock);
#else
    CHECK(pthread_mutex_lock(&host->lock) == 0);
#endif
}
static void host_unlock(Host *host)
{
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&host->lock);
#else
    CHECK(pthread_mutex_unlock(&host->lock) == 0);
#endif
}
static unsigned host_notifications(Host *host)
{
    host_lock(host);
    unsigned seen = host->notifications;
    host_unlock(host);
    return seen;
}
/* The settled callback: it only wakes the host. */
static void settled(void *context)
{
    Host *host = context;
    host_lock(host);
    ++host->notifications;
#if defined(_WIN32)
    WakeAllConditionVariable(&host->woken);
#else
    CHECK(pthread_cond_broadcast(&host->woken) == 0);
#endif
    host_unlock(host);
}
/* Sleeps until a notification after `seen`; ten quiet seconds fail the test. */
static void host_sleep(Host *host, unsigned seen)
{
    host_lock(host);
#if defined(_WIN32)
    while (host->notifications == seen)
        CHECK(SleepConditionVariableSRW(&host->woken, &host->lock, 10000, 0));
#else
    struct timespec deadline;
    CHECK(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    deadline.tv_sec += 10;
    while (host->notifications == seen)
        CHECK(pthread_cond_timedwait(&host->woken, &host->lock, &deadline) == 0);
#endif
    host_unlock(host);
}
/* Waits for a call the way an event loop would: poll, sleep until notified. */
static libbeam_error *settle(Host *host, libbeam_call *call)
{
    for (;;) {
        unsigned seen = host_notifications(host);
        libbeam_error *error = libbeam_call_wait(call, 0);
        if (!error || libbeam_error_code_of(error) != LIBBEAM_ERROR_TIMEOUT) return error;
        libbeam_error_delete(error);
        host_sleep(host, seen);
    }
}
static void reclaim(Host *host, libbeam_isolate *isolate)
{
    libbeam_reclamation *reclamation = NULL;
    ok(libbeam_isolate_stop(isolate, &reclamation), "stop");
    for (;;) {
        unsigned seen = host_notifications(host);
        libbeam_error *error = libbeam_reclamation_wait(reclamation, 0);
        if (!error) break;
        CHECK(failed(error) == LIBBEAM_ERROR_TIMEOUT);
        host_sleep(host, seen);
    }
    ok(libbeam_reclamation_wait(reclamation, 0), "a second reclamation wait");
    libbeam_reclamation *second = (libbeam_reclamation *)1;
    CHECK(failed(libbeam_isolate_stop(isolate, &second)) == LIBBEAM_ERROR_CLOSED && second == NULL);
    libbeam_reclamation_delete(reclamation);
}

static libbeam_call *call(libbeam_isolate *isolate, int starting, const char *function, const char *input)
{
    libbeam_call *out = NULL;
    libbeam_error *error = (starting ? libbeam_isolate_start : libbeam_isolate_call)(
        isolate, "async_slice", 11, function, strlen(function), (const uint8_t *)input, strlen(input), &out);
    ok(error, function);
    CHECK(out != NULL);
    return out;
}
static void expect_result(libbeam_call *done, const char *expected)
{
    const uint8_t *data = NULL;
    size_t size = 0;
    libbeam_call_result(done, &data, &size);
    CHECK(size == strlen(expected) && memcmp(data, expected, size) == 0);
}

/* --- Another thread is not the control thread. ---------------------------- */
typedef struct {
    libbeam_isolate *isolate;
    libbeam_error_code code;
} Intruder;
#if defined(_WIN32)
static DWORD WINAPI intrude(LPVOID argument)
#else
static void *intrude(void *argument)
#endif
{
    Intruder *intruder = argument;
    libbeam_call *out = (libbeam_call *)1;
    intruder->code = failed(libbeam_isolate_call(intruder->isolate, "async_slice", 11, "identity", 8,
                                                 (const uint8_t *)"x", 1, &out));
    CHECK(out == NULL);
    return 0;
}
static libbeam_error_code from_another_thread(libbeam_isolate *isolate)
{
    Intruder intruder = {isolate, 0};
#if defined(_WIN32)
    HANDLE thread = CreateThread(NULL, 0, intrude, &intruder, 0, NULL);
    CHECK(thread != NULL);
    CHECK(WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0);
    CloseHandle(thread);
#else
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, intrude, &intruder) == 0);
    CHECK(pthread_join(thread, NULL) == 0);
#endif
    return intruder.code;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    size_t async_size = 0, clock_size = 0;
    unsigned char *async_beam = read_file(argv[1], &async_size);
    unsigned char *clock_beam = read_file(argv[2], &clock_size);
    Host host;
    host_init(&host);

    CHECK(libbeam_c_api_version() == LIBBEAM_C_API_VERSION);

    /* Errors own their messages; NULL and the out-of-memory error are inert. */
    libbeam_error_delete(NULL);
    CHECK(libbeam_error_code_of(NULL) == LIBBEAM_ERROR_INVALID_ARGUMENT);
    CHECK(strcmp(libbeam_error_message(NULL, NULL), "") == 0);

    /* Options start from the C++ defaults; zero is an error, not a default. */
    libbeam_engine_options options = libbeam_engine_options_default();
    CHECK(options.memory_limit_bytes == 256u * 1024u * 1024u);
    CHECK(options.invocation_work_limit == 10000000u);
    CHECK(options.worker_threads == 0 && options.settled == NULL && options.settled_context == NULL);
    libbeam_engine *engine = (libbeam_engine *)1;
    libbeam_engine_options zero = options;
    zero.memory_limit_bytes = 0;
    CHECK(failed(libbeam_engine_create(&zero, &engine)) == LIBBEAM_ERROR_INVALID_ARGUMENT && engine == NULL);
    libbeam_engine_options orphan = options;
    orphan.settled_context = &host;
    CHECK(failed(libbeam_engine_create(&orphan, &engine)) == LIBBEAM_ERROR_INVALID_ARGUMENT && engine == NULL);
    CHECK(failed(libbeam_engine_create(NULL, NULL)) == LIBBEAM_ERROR_INVALID_ARGUMENT);

    options.worker_threads = 2;
    options.settled = settled;
    options.settled_context = &host;
    ok(libbeam_engine_create(&options, &engine), "engine");

    libbeam_isolate *isolate = NULL;
    ok(libbeam_isolate_create(engine, NULL, &isolate), "isolate");

    /* A bad group is refused with the loader's report, and leaves the Isolate loadable. */
    libbeam_bytes garbage = {(const uint8_t *)"not a BEAM", 10};
    libbeam_error *refused = libbeam_isolate_load_modules(isolate, &garbage, 1, LIBBEAM_ON_LOAD_REJECT);
    CHECK(libbeam_error_code_of(refused) == LIBBEAM_ERROR_INVALID_BEAM && message_contains(refused, "stage="));
    CHECK(failed(libbeam_isolate_load_modules(isolate, &garbage, 1, (libbeam_on_load_policy)7)) ==
          LIBBEAM_ERROR_INVALID_ARGUMENT);
    libbeam_bytes module = {async_beam, async_size};
    ok(libbeam_isolate_load_modules(isolate, &module, 1, LIBBEAM_ON_LOAD_REJECT), "load");

    /* Names exist before start, once each; a target must expose what's bound. */
    ok(libbeam_isolate_expose(isolate, "lifecycle_ready", 15), "expose");
    CHECK(failed(libbeam_isolate_expose(isolate, "lifecycle_ready", 15)) == LIBBEAM_ERROR_INVALID_STATE);
    libbeam_isolate *client = NULL;
    ok(libbeam_isolate_create(engine, NULL, &client), "client");
    libbeam_error *unbound = libbeam_isolate_bind(client, "service", 7, isolate, "absent", 6);
    CHECK(libbeam_error_code_of(unbound) == LIBBEAM_ERROR_INVALID_ARGUMENT && message_contains(unbound, "absent"));
    /* An Isolate can't bind its own names: they are already its own. */
    CHECK(failed(libbeam_isolate_bind(isolate, "self", 4, isolate, "lifecycle_ready", 15)) ==
          LIBBEAM_ERROR_INVALID_ARGUMENT);
    ok(libbeam_isolate_bind(client, "service", 7, isolate, "lifecycle_ready", 15), "bind");

    /* start, then call; results are borrowed from the call. */
    libbeam_call *first = call(isolate, 1, "identity", "ping");
    ok(settle(&host, first), "identity");
    expect_result(first, "ping");
    ok(libbeam_call_wait(first, 0), "a second wait on a finished call");
    expect_result(first, "ping");
    CHECK(failed(libbeam_isolate_load_modules(isolate, &module, 1, LIBBEAM_ON_LOAD_REJECT)) ==
          LIBBEAM_ERROR_INVALID_STATE);

    /* A parked call times out, can be cancelled, and stays cancelled. */
    libbeam_call *parked = call(isolate, 0, "park", "later");
    CHECK(failed(libbeam_call_wait(parked, 0)) == LIBBEAM_ERROR_TIMEOUT);
    CHECK(failed(libbeam_call_wait(parked, 1000000)) == LIBBEAM_ERROR_TIMEOUT);
    const uint8_t *nothing = (const uint8_t *)1;
    size_t nothing_size = 1;
    libbeam_call_result(parked, &nothing, &nothing_size);
    CHECK(nothing == NULL && nothing_size == 0);
    ok(libbeam_call_cancel(parked), "cancel");
    CHECK(failed(settle(&host, parked)) == LIBBEAM_ERROR_CANCELLED);
    CHECK(failed(libbeam_call_wait(parked, 0)) == LIBBEAM_ERROR_CANCELLED);

    /* A guest exception is the call's outcome, not the Isolate's. */
    libbeam_call *crash = call(isolate, 0, "crash", "x");
    CHECK(failed(settle(&host, crash)) == LIBBEAM_ERROR_EXCEPTION);
    libbeam_call *again = call(isolate, 0, "identity", "pong");
    ok(settle(&host, again), "identity after a crash");
    expect_result(again, "pong");

    libbeam_resource_usage usage;
    ok(libbeam_isolate_resource_usage(isolate, &usage), "resource usage");
    CHECK(usage.memory_limit_bytes == options.memory_limit_bytes && usage.invocation_work_limit == 10000000u);
    CHECK(usage.memory_current > 0 && usage.memory_peak >= usage.memory_current && !usage.closed);

    /* Virtual time is opt-in per Isolate. */
    CHECK(failed(libbeam_isolate_advance_time(isolate, 1)) == LIBBEAM_ERROR_INVALID_STATE);
    libbeam_isolate_options clock_options = libbeam_isolate_options_default();
    CHECK(!clock_options.has_memory_limit && !clock_options.virtual_time);
    clock_options.virtual_time = 1;
    clock_options.virtual_epoch_milliseconds = 946684800000u;
    clock_options.has_memory_limit = 1;
    clock_options.memory_limit_bytes = 64u * 1024u * 1024u;
    libbeam_isolate *clock = NULL;
    ok(libbeam_isolate_create(engine, &clock_options, &clock), "virtual-time isolate");
    libbeam_bytes clock_module = {clock_beam, clock_size};
    ok(libbeam_isolate_load_modules(clock, &clock_module, 1, LIBBEAM_ON_LOAD_REJECT), "load virtual_clock");
    libbeam_call *entry = NULL;
    ok(libbeam_isolate_start(clock, "virtual_clock", 13, "entry", 5, NULL, 0, &entry), "virtual_clock:entry");
    ok(settle(&host, entry), "virtual_clock:entry");
    expect_result(entry, "ok");
    ok(libbeam_isolate_advance_time(clock, 1500), "advance");
    libbeam_call *advanced = NULL;
    ok(libbeam_isolate_call(clock, "virtual_clock", 13, "advanced", 8, NULL, 0, &advanced), "advanced");
    ok(settle(&host, advanced), "virtual_clock:advanced");
    expect_result(advanced, "ok");
    ok(libbeam_isolate_resource_usage(clock, &usage), "virtual-time usage");
    CHECK(usage.memory_limit_bytes == 64u * 1024u * 1024u);

    /* Only the control thread may use the handles. */
    CHECK(from_another_thread(isolate) == LIBBEAM_ERROR_INVALID_STATE);

    /* Shutdown waits for nothing: busy while handles live, then closed. */
    CHECK(failed(libbeam_engine_shutdown(engine)) == LIBBEAM_ERROR_BUSY);
    libbeam_call_delete(first);
    libbeam_call_delete(parked);
    libbeam_call_delete(crash);
    libbeam_call_delete(again);
    libbeam_call_delete(entry);
    libbeam_call_delete(advanced);
    reclaim(&host, client);
    reclaim(&host, clock);
    reclaim(&host, isolate);
    libbeam_isolate_delete(client);
    libbeam_isolate_delete(clock);
    libbeam_isolate_delete(isolate);
    ok(libbeam_engine_shutdown(engine), "shutdown");
    CHECK(failed(libbeam_engine_shutdown(engine)) == LIBBEAM_ERROR_CLOSED);
    libbeam_engine_delete(engine);

    CHECK(host_notifications(&host) > 0);
    free(async_beam);
    free(clock_beam);
    printf("c_api_test: %u settled notifications\n", host_notifications(&host));
    return 0;
}
