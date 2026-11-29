<!--
%CopyrightBegin%

SPDX-License-Identifier: Apache-2.0

Copyright 2026 Leandro Ostera <leandro@ostera.io>

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

%CopyrightEnd%
-->

# libbeam

**Fast, resource-limited BEAM isolates for embedded Erlang workloads.** Scale a C++
host across independent Erlang worlds without booting a full BEAM VM for each one.
A shared immutable `Engine` creates `Isolate`s with private module namespaces,
process and application state, atoms, accounting, and reclamation lifecycle. Load
verified BEAM module groups and exchange bounded binary requests and responses.

## libbeam Isolates start about 850× faster

| Startup operation | Median | p95 |
| --- | ---: | ---: |
| **libbeam Isolate creation** | **188 µs** | **274–284 µs** |
| Fresh Erlang VM boot | 159 ms | 181–198 ms |

In this preliminary local comparison, libbeam's median Isolate startup was about
**850× faster** than booting a fresh Erlang VM. Measured in two runs of 30 samples on
an Apple M4 Pro / macOS 26.6.2, using an optimized libbeam build and OTP 29. Startup
only; no application or module workload was included. Treat these as indicative
measurements, not a cross-machine guarantee.

## Isolates run in parallel

An Engine runs its Isolates on a pool of worker threads, one per online CPU by default. Each
Isolate runs on one worker at a time, so the code inside it is single-threaded; different
Isolates run at the same time. In a local run, four CPU-bound Isolates on four workers finished
in about the time of one, and about three times faster than on one worker
(`//libbeam:parallel_engine_test`).

```cpp
libbeam::EngineOptions options;
options.worker_threads = 1; // one thing at a time, as earlier versions ran
auto serial = std::get<libbeam::Engine>(libbeam::Engine::create({}, options));
```

Like V8's, this Isolate is the unit of single-threaded execution: a worker holds an Isolate's
lock while it runs it, as a V8 embedder holds a `v8::Locker`. Host control on an Isolate takes
the same lock; a busy Isolate yields to it within one slice. The design, and how it compares
with V8 and workerd, is in [RFD0001](docs/rfds/RFD0001-multithreaded-engine.md). Through the C
API, a custom allocator gets one worker unless more are requested, in which case it must be
thread-safe.

## Finite resource budgets

Isolates have configurable finite resource limits. Defaults are **256 MiB** of
accounted memory and **10 million invocation work units**; work units estimate
runtime effort and are not a wall-clock CPU-time guarantee. Request and response
payloads are bounded as well. This gives hosts explicit controls over embedded BEAM
workloads while keeping each Isolate's state and reclamation lifecycle independent.

### Deterministic virtual time for tests

Tests can opt an Isolate into a virtual clock. Its monotonic clock starts at zero, its system
clock starts at the configured Unix epoch, and non-zero timer/receive deadlines expire only as
the host or the opt-in auto-advance driver moves virtual time:

```cpp
libbeam::ResourceOverrides options;
options.virtual_time = libbeam::VirtualTimeOptions{946684800000, true}; // epoch, auto-advance
auto isolate = std::get<libbeam::Isolate>(engine.create_isolate(options));
```

Advancement is per Isolate and never moves backwards. With `auto_advance`, a worker jumps
that Isolate's clock to its next receive or timer deadline only when no Isolate in the Engine
has runnable guest work, so a call blocked on a timer can complete without wall-clock sleeping,
and tests across Isolates advance in a reproducible order. Leave it off when
tests need to inspect state before a deadline, and use `Isolate::advance_time()` explicitly.
Isolates without `virtual_time` retain host-clock behavior; calls to `advance_time` on them fail.
Host-side `Call::wait_until` deadlines remain real timeouts. This prototype controls clocks and
timer ordering; it does not seed Erlang randomness or claim full deterministic process
scheduling/replay.

## Sending messages between Isolates

Isolates of one Engine can message each other by name. Before start, a service Isolate exposes
one of its registered names, and a client binds a name of its own to it:

```cpp
service.expose("my_service");
client.bind("my_service", service, "my_service"); // local name, target, exposed name
```

In the client, `my_service ! Msg` (or `erlang:send/2`) delivers `Msg` to whichever process the
service has registered as `my_service`. When no process is registered, or the service has
stopped, the name behaves as unregistered and the send raises `badarg`. The client can't
`register/2` a bound name.

The message is copied into the service's namespace, and its atoms are interned there. The
service may be running on another worker; the client then queues the encoded message and the
service decodes it before it next runs. Messages from one sender arrive in send order. Messages carry data only: atoms, numbers, binaries, lists, tuples, and maps of up to 32
keys. A PID, reference, fun or port means nothing in another Isolate, so sending one raises
`badarg`. Replies travel through a binding in the other direction (the service binds a name the
client exposes), and bindings in both directions don't keep either Isolate alive.

The service pays for what it receives. Each delivered message is held in the service's
accounted memory and handled under a fresh invocation work budget, so a message whose handling
exhausts it kills only the process that received it. A message the service lacks memory for is
dropped, as one sent to a dead process would be; it never fails the client.

libbeam is built additively from selected BEAM components, rather than by stripping
a whole OTP runtime down. It implements a selected BEAM profile—not a full OTP node—and
grants no ambient filesystem, network, port, distribution, host-control, or
native-library authority. The C core and thin C++ interface provide an experimental
embedding surface, not a security boundary for untrusted workloads.

## Embedding from C, Rust or anything else

[`libbeam.h`](libbeam/include/libbeam/libbeam.h) is a C API with the C++ API's
semantics: opaque handles, and functions that return an owned error or `NULL`. A host
with its own event loop passes a `settled` callback when it creates the Engine. A worker
calls it, outside libbeam's locks, after calls settle, and the host polls its pending
calls when woken instead of on a timer:

```c
libbeam_engine_options options = libbeam_engine_options_default();
options.settled = wake_my_loop;      /* uv_async_send, an eventfd write, an unpark */
options.settled_context = loop;
libbeam_engine *engine;
libbeam_error *error = libbeam_engine_create(&options, &engine);
```

`bazel build --config=release //libbeam:dist` writes the headers, the static archives and
`lib/link.txt`, the libraries to link with on this OS, for builds outside Bazel. midgard's
Rust runtime links it this way. The design is in [RFD0004](docs/rfds/RFD0004-c-api-for-hosts.md).

## Layout

- [`beam/`](beam/): tracked OTP source/reference plus the prior subtractive experiment.
  This is modified source, not a pristine upstream checkout or a submodule.
- [`libbeam/`](libbeam/): the new additive C core under `core/`, C++ embedding
  interface, unchanged acceptance examples and native Bazel tests.

The experimental API is in [`engine.hpp`](libbeam/include/libbeam/engine.hpp), and its
C twin in [`libbeam.h`](libbeam/include/libbeam/libbeam.h).
Executable contracts and real compiler fixtures live in [`libbeam/tests/`](libbeam/tests/).
Historical full-ERTS/Realm tooling is retired, not an alternate runtime backend.

## Build and test

libbeam builds and passes its suite on macOS, Linux and Windows. Use Bazel
**9.3.0**, Erlang/OTP 29 or newer, Elixir >= 1.21 and Perl everywhere, plus:

- **macOS:** Xcode's clang and zlib.
- **Linux:** GCC or Clang, zlib and binutils.
- **Windows:** LLVM's clang-cl with the Visual Studio 2022 Build Tools and the
  Windows SDK, Git for Windows (its bash runs the genrules) and Strawberry Perl.
  Set `BAZEL_SH` to Git's `usr\bin\bash.exe` and `BAZEL_LLVM` to the LLVM
  install. zlib comes from the Bazel Central Registry. A few tests of POSIX
  mechanisms themselves are skipped.

Reuse incremental outputs:

```sh
bazel build //libbeam:libbeam
bazel test //...
bazel test --config=release //...
bazel test --config=ubsan //...
```

The normal loop is change → focused native regression → fix → continue. Broader
runs retain the shared validation lock and a final read-only freshness check.
Native tools and retained OTP Perl generators supply build inputs; no Python or
libbeam CMake/CTest path remains. CI runs native Bazel tests in all three configurations.
Historical full-ERTS/Realm results are not current-runtime acceptance.

## Source provenance and licenses

The OTP baseline is upstream commit `cca4e72510a97cfca6427602d3da8a22d5ff7a33`
(`30.0-rc0`), imported directly from `https://github.com/erlang/otp.git`. The only
initial libbeam-specific source change separated ordinary OTP startup phases in
`beam/erts/emulator/beam/erl_init.c`. Subsequent direct emulator edits add experimental
returning-startup mechanics; the current Engine and Isolate runtime lives in `libbeam/`,
not in a full OTP node lifecycle. This repository retains its own earlier snapshot
history, without importing upstream Git history or maintaining a separate patch series.

OTP licenses, attribution and bundled third-party notices remain under
[`beam/LICENSE.txt`](beam/LICENSE.txt), [`beam/LICENSES/`](beam/LICENSES/) and the
individual source files. See [`beam/README.md`](beam/README.md) for upstream project
information.

Upstream-shipped bootstrap/preloaded BEAM files and intentional binary fixtures
remain exactly as upstream tracks them. Locally regenerated BEAMs and build output
belong only in build worktrees, not source commits.
