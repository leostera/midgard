/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * Runs the Durable Object's shim natively, as src/isolate.ts drives it: boots
 * a shipment, then makes `midgard.bytes.v1` GET requests, sleeping until the
 * next timer whenever a call waits on one. Usage:
 *   smoke SHIPMENT MODULE FUNCTION PATH...
 * MD_MEMORY_MIB sets the Isolate's memory limit (default 64).
 */
#define _POSIX_C_SOURCE 200809L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MD_PENDING 1000
#define TIMEOUT_NS 2000000000ull

int md_boot(const uint8_t *, size_t, size_t, uint64_t);
typedef struct libbeam_call libbeam_call;
libbeam_call *md_call(const char *, size_t, const char *, size_t, const uint8_t *, size_t);
int md_code(void);
int md_wait(libbeam_call *);
uint64_t md_next_timer(void);
int md_cancel(libbeam_call *, const char *);
const uint8_t *md_result(libbeam_call *);
size_t md_result_size(libbeam_call *);
void md_release(libbeam_call *);
const char *md_error(void);
size_t md_memory(int);

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* A request frame from "PATH" (a GET) or "METHOD PATH[?QUERY] [BODY]". */
static size_t request(uint8_t *frame, const char *spec)
{
    const char *method = "GET", *target = spec, *body = "";
    size_t method_size = 3;
    const char *space = strchr(spec, ' ');
    if (space) {
        method = spec; method_size = (size_t)(space - spec); target = space + 1;
        const char *rest = strchr(target, ' ');
        body = rest ? rest + 1 : "";
        target = strndup(target, rest ? (size_t)(rest - target) : strlen(target));
    }
    const char *question = strchr(target, '?');
    size_t path_size = question ? (size_t)(question - target) : strlen(target);
    const char *query = question ? question + 1 : "";
    size_t query_size = strlen(query), body_size = strlen(body), n = 0;
    frame[n++] = 1; frame[n++] = (uint8_t)method_size;
    frame[n++] = (uint8_t)(path_size >> 8); frame[n++] = (uint8_t)path_size;
    frame[n++] = (uint8_t)(query_size >> 8); frame[n++] = (uint8_t)query_size;
    frame[n++] = 0;                                       /* headers */
    frame[n++] = (uint8_t)(body_size >> 8); frame[n++] = (uint8_t)body_size;
    memcpy(frame + n, method, method_size); n += method_size;
    memcpy(frame + n, target, path_size); n += path_size;
    memcpy(frame + n, query, query_size); n += query_size;
    memcpy(frame + n, body, body_size); n += body_size;
    return n;
}

/* A call to its end, alone: steps out for each timer, gives up when it waits
 * on nothing (no other call could send it a message) or past TIMEOUT_NS. */
static int call(libbeam_call **out, const char *module, const char *function, const uint8_t *frame, size_t length)
{
    uint64_t deadline = now_ns() + TIMEOUT_NS;
    libbeam_call *call = *out = md_call(module, strlen(module), function, strlen(function), frame, length);
    if (!call) return md_code();
    int code = md_wait(call);
    while (code == MD_PENDING) {
        uint64_t next = md_next_timer();
        if (next == UINT64_MAX) return md_cancel(call, "the call waits on a message nothing will send"), -1;
        if (now_ns() + next > deadline) return md_cancel(call, "the call didn't answer in time"), -1;
        struct timespec pause = {(time_t)(next / 1000000000ull), (long)(next % 1000000000ull)};
        nanosleep(&pause, NULL);
        code = md_wait(call);
    }
    return code;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) { fprintf(stderr, "usage: %s SHIPMENT MODULE FUNCTION PATH...\n", argv[0]); return 2; }
    FILE *file = fopen(argv[1], "rb");
    if (!file) { perror(argv[1]); return 1; }
    static uint8_t shipment[1 << 25];
    size_t size = fread(shipment, 1, sizeof shipment, file);
    fclose(file);
    const char *mib = getenv("MD_MEMORY_MIB");
    uint64_t started = now_ns();
    int code = md_boot(shipment, size, (size_t)(mib ? atoi(mib) : 64) << 20, 10000000);
    if (code) { fprintf(stderr, "boot failed (%d): %s\n", code, md_error()); return 1; }
    printf("booted in %llu ms; isolate memory %zu bytes, %zu at most\n",
           (unsigned long long)((now_ns() - started) / 1000000), md_memory(0), md_memory(1));
    int failed = 0;
    for (int i = 4; i < argc; ++i) {
        uint8_t frame[4096];
        size_t length = request(frame, argv[i]);
        started = now_ns();
        libbeam_call *handle = NULL;
        code = call(&handle, argv[2], argv[3], frame, length);
        unsigned long long ms = (now_ns() - started) / 1000000;
        const uint8_t *out = handle && !code ? md_result(handle) : NULL;
        size_t out_size = out ? md_result_size(handle) : 0;
        if (code) printf("%s -> failed in %llu ms: %s\n", argv[i], ms, md_error());
        else if (out_size < 5 || out[0] != 2) printf("%s -> not a response frame\n", argv[i]);
        else printf("%s -> %u %.*s in %llu ms\n", argv[i], out[1] << 8 | out[2], (int)(out_size - 5), (const char *)out + 5, ms);
        failed += code || out_size < 5 || out[0] != 2;
        if (handle) md_release(handle);
    }
    printf("isolate memory: %zu bytes now, %zu at most\n", md_memory(0), md_memory(1));
    return failed ? 1 : 0;
}
