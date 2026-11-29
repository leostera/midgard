# RFD0004 - A C API for hosts

- Feature Name: `c-api`
- Status: Implemented
- Author: Leandro Ostera
- Start Date: 2026-11-28
- Updated: 2026-11-29

## Summary

libbeam's only public API is C++ (`include/libbeam/engine.hpp`), and a host
can only find out that a call finished by asking. This RFD adds three things
for hosts written in other languages and hosts with their own event loops:

1. **A C API**, `include/libbeam/libbeam.h`. It mirrors the C++ API one to
   one, with opaque handles and owned error objects, and is implemented on top
   of it.
2. **A settled notification.** An Engine option names a callback that libbeam
   calls, outside its locks, after a call settles or an Isolate finishes
   reclaiming. A host wakes its own loop from it and stops polling.
3. **`//libbeam:dist`**, a directory with the headers, the static archives and
   the libraries to link them with, for builds that don't use Bazel.

The first user is midgard's runtime binary, which is written in Rust.

## Motivation

midgard's runtime is moving from an Elixir application that drives a C++
helper over a Port to a single Rust binary (midgard RFD0006). It needs to call
libbeam from Rust, and it needs to wait on libbeam and on its sockets at once.

- **Rust can't call the C++ API.** Its types are classes, `std::variant`,
  `std::optional` and `std::string`. Bridging them with `cxx` or `bindgen`
  means generated code on both sides and a C++ toolchain in every Rust build
  script. A C ABI is what every language can call: Rust, Go, Zig, Swift, an
  Erlang NIF.
- **Hosts poll.** `Call::wait_until` blocks one thread on one call. A host
  with many calls in flight and its own I/O has to poll them all.
  midgard's `libbeam_host.cpp` does exactly that: it polls every pending call
  and then sleeps in `poll(2)` for 2 ms, so a call that finishes waits up to
  2 ms to be noticed, and an idle host with calls in flight wakes 500 times a
  second.
- **Non-Bazel builds link by hand.** midgard's `native/build.sh` and its
  Dockerfile build `//libbeam:libbeam` and `//libbeam:core` and then name
  `bazel-bin/libbeam/liblibbeam.a`, `libcore.a`, `-lz` and `-pthread`
  themselves. The link line differs per OS (Windows needs zlib and compiler-rt
  archives instead), and every consumer has to know that.

## Goals

- A C11 header that compiles as C and as C++, and covers everything the C++
  API does: Engines, Isolates, module groups, start and call, cancel, stop and
  reclamation, names, virtual time and resource usage.
- The same semantics and diagnostics as the C++ API, including the
  control-thread rule and load reports.
- A host learns that something settled without polling and without a thread
  per call, in a way that works with any event loop on any OS.
- One build target that gives a non-Bazel build everything it needs, link
  line included.

## Non-goals

- A stable ABI. Like the C++ API, the C API is experimental, and
  `LIBBEAM_C_API_VERSION` changes when it does.
- Language bindings. The Rust crates live with their user, in midgard.
- A shared library. The archives are static, as they are today.
- Per-call completion queues. See [Future possibilities](#future-possibilities).

## Guide-level explanation

A host creates an Engine, an Isolate, loads a module group and calls into it:

```c
#include <libbeam/libbeam.h>

libbeam_engine *engine;
libbeam_error *error = libbeam_engine_create(NULL, &engine);
if (error) { report(error); libbeam_error_delete(error); return 1; }

libbeam_isolate *isolate;
error = libbeam_isolate_create(engine, NULL, &isolate);

libbeam_bytes modules[] = {{beam, beam_size}};
error = libbeam_isolate_load_modules(isolate, modules, 1, LIBBEAM_ON_LOAD_REJECT);

libbeam_call *call;
error = libbeam_isolate_start(isolate, "worker", 6, "handle", 6,
                              (const uint8_t *)"ping", 4, &call);
error = libbeam_call_wait(call, UINT64_MAX);   /* NULL: it returned a binary */

const uint8_t *reply; size_t reply_size;
libbeam_call_result(call, &reply, &reply_size);
```

Every fallible function returns a `libbeam_error *`: `NULL` on success, or an
error the caller owns and deletes. `libbeam_error_code` says what kind it is
and `libbeam_error_message` carries the same diagnostic the C++ API gives,
such as `unsupported BEAM profile or import (stage=unresolved import,
import_index=3, mfa="lists":"seq"/2)`.

A host with its own event loop passes a callback when it creates the Engine:

```c
static void settled(void *context) {
    uv_async_send(context);          /* or write to an eventfd, unpark a thread */
}

libbeam_engine_options options = libbeam_engine_options_default();
options.settled = settled;
options.settled_context = &async;
libbeam_engine_create(&options, &engine);
```

When the loop wakes, it polls its pending calls with a zero timeout and
handles the ones that finished. The callback runs on a libbeam worker, never
while libbeam holds a lock and never inside the host's own libbeam calls, so
it only has to wake the loop.

A build outside Bazel uses the dist directory:

```sh
bazel build --config=release //libbeam:dist
ls bazel-bin/libbeam/dist
# include/libbeam/{libbeam.h,engine.hpp}  lib/{liblibbeam.a,libcore.a}  lib/link.txt
cat bazel-bin/libbeam/dist/lib/link.txt
# static=libbeam
# static=core
# dylib=z
# dylib=m
# dylib=c++
```

Each line of `link.txt` is a library for the linker, in Cargo's
`rustc-link-lib` syntax, so a Rust `build.rs` prints them as they are.

## Reference-level explanation

### The header

`libbeam.h` declares four opaque handle types (`libbeam_engine`,
`libbeam_isolate`, `libbeam_call`, `libbeam_reclamation`) and one error type.
Each handle maps to the C++ class of the same name and owns one instance of it.
Names and payloads are pointer and size pairs; nothing is NUL-terminated
except error messages.

| C | C++ |
|---|---|
| `libbeam_engine_create(options, &engine)` | `Engine::create(limits, options)` |
| `libbeam_engine_shutdown(engine)` | `Engine::shutdown(deadline)` |
| `libbeam_isolate_create(engine, options, &isolate)` | `Engine::create_isolate(overrides)` |
| `libbeam_isolate_load_modules(isolate, modules, count, policy)` | `Isolate::load_modules` |
| `libbeam_isolate_expose`, `libbeam_isolate_bind` | `Isolate::expose`, `Isolate::bind` |
| `libbeam_isolate_start`, `libbeam_isolate_call` | `Isolate::start`, `Isolate::call` |
| `libbeam_isolate_advance_time`, `libbeam_isolate_resource_usage` | the same |
| `libbeam_isolate_stop(isolate, &reclamation)` | `Isolate::stop` |
| `libbeam_call_wait(call, timeout_ns)`, `libbeam_call_result` | `Call::wait_until` |
| `libbeam_call_cancel` | `Call::cancel` |
| `libbeam_reclamation_wait(reclamation, timeout_ns)` | `Reclamation::wait_until` |
| `libbeam_*_delete` | the destructors |

Options are plain structs with `_default()` constructors that hold the C++
defaults, so a zero field is an error rather than a silent default, as in
C++: `memory_limit_bytes` 256 MiB, `invocation_work_limit` 10 million,
`worker_threads` 0 (one per online CPU).

Timeouts are relative nanoseconds. `0` polls and `UINT64_MAX` waits forever.

### Errors

`libbeam_error_code` has the C++ `ErrorCode` values, numbered from 1 so that
they are stable across the boundary. Errors are heap objects the caller
deletes. If libbeam can't allocate one, it returns a static out-of-memory
error with code `LIBBEAM_ERROR_LIMIT`, which `libbeam_error_delete` ignores,
so a caller never has to tell the two apart.

No C++ exception crosses the boundary. The C++ API already returns allocation
failures as `ErrorCode::limit`; the C layer also catches anything else and
returns `LIBBEAM_ERROR_INTERNAL`.

### Calls and results

`libbeam_call_wait` returns `NULL` once the call has returned a binary, and
`libbeam_call_result` then borrows it until the call is deleted. A call that
hasn't settled by the timeout returns `LIBBEAM_ERROR_TIMEOUT` and can be
waited on again. Once a call has settled, every later wait gives the same
outcome: the C++ handle consumes its completion once, and the C handle keeps
what it returned. That matters to callers that wait, get woken and wait again.

### The settled notification

`libbeam_engine_options` has `settled` and `settled_context`; the C++
`EngineOptions` has the same pair. libbeam calls `settled(settled_context)`
after one or more of these happen:

- a call settles: it returns, raises, hits a limit or is cancelled;
- an Isolate's reclamation completes.

The rules:

- **It runs on a worker, outside every libbeam lock.** The worker that ran
  the Isolate calls it after releasing the world (or serial Engine) mutex. So
  the callback can take the host's own locks without ordering against
  libbeam's, which the rest of the C++ API already promises ("No host
  callbacks run under VM locks"). It must not call libbeam, must not block
  and must return quickly.
- **It never runs inside the host's own calls.** Something can settle while
  the control thread is inside libbeam: a cancel that finishes a call at once,
  a stop that reclaims an Isolate no worker ever ran, deleting an Isolate with
  calls in flight. Those aren't announced; the host polls after such calls
  before it sleeps, as any event loop checks after doing work itself. A first
  version announced them from the control thread, and a host that held its
  own mutex while polling deadlocked against its own callback
  (`api_settled_test` caught it).
- **Notifications coalesce.** Two calls settling close together may produce one
  notification, and a notification can arrive with nothing new settled. After
  one, a host polls (`timeout_ns = 0`) every handle it is waiting on.
- **None is lost.** A settle that happens after a notification starts produces
  another one. libbeam sets an Engine flag when something settles, under the
  lock that published the result, and clears it just before calling the
  callback. Whoever clears it calls the callback. A host that polls after
  being woken therefore sees everything that settled before the wake.
- **Lifetime.** The callback and its context must stay valid until
  `libbeam_engine_shutdown` succeeds, which joins the workers. A host that
  never shuts the Engine down keeps them valid for the life of the process.

`settle()` in `world.c` sets the flag only when the world isn't borrowed by
host control, and `run()` in `executor.c` checks it right after releasing the
world's lock. The cost when no callback is set is one predictable branch.

### `//libbeam:dist`

A rule in `bazel/dist.bzl` writes a directory:

```text
dist/
  include/libbeam/libbeam.h
  include/libbeam/engine.hpp
  lib/liblibbeam.a   lib/libcore.a        (libbeam.lib and core.lib on Windows)
  lib/link.txt
```

On Windows `lib/` also gets the zlib and compiler-rt archives the core
links. `link.txt` lists, one per line, what to link and in which order:
the two archives, then the core's system libraries (`z`, `m` and `pthread`
on macOS and Linux) and the C++ runtime (`c++` on macOS, `stdc++` on Linux).
`runtime_linkage_test` already pins which libraries the core links. The rule
reads them from the same `CORE_LINKOPTS` and `CORE_DEPS` lists, so the two
can't drift apart.

### Invariants

- The C API adds no behaviour: each function is the C++ function it maps to,
  with the same checks and diagnostics.
- No C++ exception or C++ type crosses the C boundary.
- The settled callback runs only on workers, never under a libbeam lock, and
  a settle on a worker is never left without a later callback.
- Every C function except the `libbeam_error_*` functions is a control-thread
  operation, as its C++ counterpart is. A call from another thread returns
  `LIBBEAM_ERROR_INVALID_STATE`.

## Testing

- `c_api_test`, written in C11, drives an Isolate through the header: load,
  start and call, a guest exception, a timeout and a cancel, a bad BEAM with
  its load report, names before and after start, virtual time, resource
  usage, stop and reclamation, shutdown with live handles and after, and a
  control-thread violation from a second thread.
- The same test counts settled notifications: a host thread that sleeps on its
  own condition variable, and only wakes from the callback, sees every call it
  starts finish.
- `api_settled_test`, in C++, checks that the callback runs for calls on
  several workers at once, under TSan.
- midgard's Rust crates link `//libbeam:dist` on macOS and Linux.

## Drawbacks

- Two public headers to keep in step. The C one is implemented on the C++
  one, so behaviour can't diverge, but each new C++ function needs a C twin.
- The callback is a sharp tool: a host that calls libbeam from it, or blocks in
  it, gets errors or stalls. It is the same contract as libuv's
  `uv_async_send` or a Unix signal handler, and it is documented as such.
- Coalesced notifications mean a host polls every pending call per wake, which
  is O(calls in flight). At libbeam's bounds (64 calls per Isolate), that
  is cheap; a host with thousands of Isolates may want the per-call queue
  below.

## Alternatives

- **`cxx` or `bindgen` over the C++ API.** No new header, but every Rust
  build compiles generated C++, and the next language starts over.
- **A C API over `core/world.h` directly.** One layer fewer, but the
  control-thread checks, deadline handling and load diagnostics live in
  `src/engine.cpp`, and would be written twice.
- **A file descriptor to wait on** (`eventfd`, a pipe, a kqueue user event).
  Natural for `epoll`/`kqueue` loops, but Windows loops use IOCP or events,
  and Rust's and Go's runtimes don't hand out their pollers. A callback can
  wrap any of these; an fd can't become a callback without a thread.
- **A blocking "wait for any call" function.** Needs a thread parked in
  libbeam per host loop, which is the thread the callback saves.
- **Do nothing.** The Rust runtime would poll on a timer like
  `libbeam_host.cpp`, paying latency or idle wakeups, and would compile the
  C++ API through a bridge.

## Prior art

- **Wasmtime's C API** (`wasm.h`, `wasmtime.h`): opaque handles, functions
  that return an owned `wasmtime_error_t *` or `NULL`, and a separate
  accessor for the message. libbeam follows that shape.
- **libuv's `uv_async_send`**: the one function that may be called from any
  thread, and the canonical way to wake a loop. Its contract (coalesced, safe
  from any thread, does no work itself) is the settled callback's.
- **V8** has no C API; embedders call C++ directly, and `v8::Platform`
  callbacks like `PostTask` run on whatever thread V8 is on. libbeam's callback
  is narrower: it carries no work, only a wake.
- **SQLite's C API** shows a C interface can be the primary, durable surface
  of a library written for embedding.

## Unresolved questions

- Whether the callback should say which Isolate settled something, so a host
  with many Isolates polls only those. Deferred until a host needs it.
- Windows: the dist rule copies zlib and compiler-rt archives, but no Rust
  host has linked them yet.

## Future possibilities

- A per-Engine completion queue: the host passes a tag with each call, and
  after a notification drains (tag, status) pairs instead of polling.
- A shared library build with an exported symbol list, once the API is stable.
- Preparing a module group (decode and verify) off the control thread, and
  only publishing it there, so that admitting a large group doesn't stall a
  host's other Isolates.
