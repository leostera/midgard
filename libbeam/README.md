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

## Native functions from the host

Guest code can't load native code, but the program embedding libbeam can give an Isolate
functions of its own, for a NIF stub module the guest ships (an `on_load` that calls
`erlang:load_nif/2`, and stubs that call `erlang:nif_error/1`):

```c
static const libbeam_native_function functions[] = {{"query", 2, query}};
libbeam_native_library library = {"my_platform", "my_sqlite", functions, 1, &db};
libbeam_isolate_add_natives(isolate, &library);   /* before my_sqlite loads */
```

libbeam binds `my_sqlite` when it loads, instead of running its `on_load`: each export the
library defines calls the host's function, and the others stay unavailable, as in a module
whose NIF was denied. A function gets its arguments as one list in external term format and answers
once, with `libbeam_native_return` or `libbeam_native_raise`. Arguments and answers hold data
only, as messages between Isolates do. The C++ API has the same as `Isolate::add_natives`. The
design is in [RFD0005](docs/rfds/RFD0005-native-bindings.md).

## Without threads

Built for a host with no threads, such as WebAssembly in a Cloudflare Worker
(`BEAM_HOST_DRIVEN`, set on its own for Emscripten without pthreads), the Engine starts no
threads. Waiting on a call runs the Isolate on the caller's thread; when nothing can run until
a timer is due, the wait returns, and `libbeam_engine_next_timer` says how long the host should
let pass before it waits again. [`experiments/libbeam-durable-object`](../experiments/libbeam-durable-object)
runs an Isolate this way in a Durable Object.

libbeam is built additively from selected BEAM components, rather than by stripping
a whole OTP runtime down. It implements a selected BEAM profile—not a full OTP node—and
grants no ambient filesystem, network, port, distribution, host-control, or
native-library authority: native functions are only those its host adds. The C core and thin C++ interface provide an experimental
embedding surface, not a security boundary for untrusted workloads.

## Embedding from C, Rust or anything else

[`libbeam.h`](include/libbeam/libbeam.h) is a C API with the C++ API's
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

Rust links libbeam through the `libbeam-sys` crate, which this directory is, as
midgard's runtime does. Anything else links its bundle:
`cargo run --release -p libbeam-dist -- DIR` writes the headers, the static archives and
`lib/link.txt`, the libraries to link with on this OS, and each release carries one. The
design is in [RFD0004](docs/rfds/RFD0004-c-api-for-hosts.md).

## Layout

- [`libbeam/`](./): the `libbeam-sys` crate. The C core is under `core/`, the
  C++ and C embedding interfaces under `include/` and `src/`, and the tables
  generated from OTP under `generated/`.
- [`regen/`](regen/): `libbeam-regen`, which writes `generated/` and the compiled
  test fixtures, and audits what libbeam adapted from OTP.
- [`tests/`](tests/): `libbeam-tests`. Rust tests of the engine, the C and C++ test
  programs that `build.rs` compiles, and the fixtures.
- [`dist/`](dist/): `libbeam-dist`, which writes the C and C++ bundle.
- OTP's sources aren't in the repository. `libbeam-regen` fetches them at the
  commit pinned in [`regen/otp.toml`](regen/otp.toml); libbeam's generated tables
  and preloaded `erlang.erl` come from them, and its audits compare what libbeam
  adapted with the originals.

The experimental API is in [`engine.hpp`](include/libbeam/engine.hpp), and its
C twin in [`libbeam.h`](include/libbeam/libbeam.h).
Executable contracts and real compiler fixtures live in [`libbeam/tests/`](tests/).
Historical full-ERTS/Realm tooling is retired, not an alternate runtime backend.

## Build and test

Cargo builds and tests libbeam on macOS, Linux and Windows ([RFD0009](../docs/rfds/RFD0009-cargo-builds-libbeam.md)).
Building needs Rust and a C11/C++17 compiler: Xcode's clang, GCC or Clang, or on
Windows LLVM's clang-cl (`CC=clang-cl CXX=clang-cl`) with the Visual Studio Build
Tools. zlib comes from crates.io. Testing also needs Erlang/OTP 29 and Elixir 1.21
or newer on the `PATH`: some tests build their inputs with them, and the oracles
ask OTP for the answer.

```sh
cargo build -p libbeam-sys
cargo test -p libbeam-tests                      # every test of libbeam
cargo test -p libbeam-tests --test oracles       # one file: bifs, bindings, engine, hello_worker, oracles, parallel, programs
cargo test -p libbeam-tests isolate              # the tests whose names contain "isolate"
LIBBEAM_SANITIZE=undefined cargo test -p libbeam-tests --target-dir target/ubsan
LIBBEAM_SANITIZE=thread cargo test -p libbeam-tests --target-dir target/tsan      # macOS
cargo bench -p libbeam-tests --bench scheduler   # bench/scheduler
```

`LIBBEAM_SANITIZE` instruments libbeam and the C test programs, and links the
sanitizer's runtime into everything that links libbeam. On Linux, TSan must also
see the Rust side's synchronization, so rustc instruments it too, on nightly:

```sh
LIBBEAM_SANITIZE=thread RUSTFLAGS=-Zsanitizer=thread cargo +nightly test -Zbuild-std \
  --target x86_64-unknown-linux-gnu -p libbeam-tests --tests --target-dir target/tsan
```

The C tests of libbeam's internals are programs under `tests/`, each run by one
`c_test!` line in `tests/tests/programs.rs`; a new one is also a line in
`tests/build.rs`'s `PROGRAMS`. Tests of the engine through its public API are Rust.
A few tests of POSIX mechanisms themselves are skipped on Windows.

Building never generates anything. `libbeam-regen` writes the generated tables
and the compiled fixtures, and they are committed. Run it after changing a
fixture, a table's inputs or the OTP pin, with OTP 29.1.2 (erlc records its
version in every `.beam`), Perl, and network access the first time:

```sh
cargo run -p libbeam-regen                # write
cargo run -p libbeam-regen -- --check     # what CI runs: regenerate twice and diff
```

Historical full-ERTS/Realm results are not current-runtime acceptance.

## Source provenance and licenses

libbeam adapts OTP's emulator instead of patching it. `libbeam-regen` fetches OTP at
upstream commit `f38c774b2f2efd236f57279471e09d10094a839c` of
`https://github.com/erlang/otp` (2026-10-12, `30.0-rc0`), pinned in
[`regen/otp.toml`](regen/otp.toml) by the sha256 of GitHub's archive of that commit. The
files libbeam takes from OTP, under `core/otp/` and `tools/otp/`, keep upstream's bytes
or record how they differ, and regen's audits check them and the OTP sources they came
from against reviewed hashes. Moving to a newer OTP is a change of the pin, and
`regen --check` then names every source that changed.

libbeam is Apache-2.0 ([`LICENSE`](LICENSE)), like OTP. OTP's licenses, attribution and
bundled third-party notices stay in its sources: `LICENSE.txt`, `LICENSES/` and the
individual files.

The compiled fixtures in `tests/generated/` and beside the examples are committed
because `libbeam-regen` writes them; CI checks they are what the sources produce.
Anything else a build or test writes stays in `target/`.
