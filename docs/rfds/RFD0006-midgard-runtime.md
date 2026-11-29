# RFD0006 - The midgard runtime binary

- Feature Name: `midgard-runtime`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-11-28
- Updated: 2026-11-29

## Summary

Ship Midgard as one Rust binary, `midgard`, that runs workers on libbeam. `midgard serve` starts a runtime that serves HTTP on its sockets and, when asked to, takes deploys through a separate control API: upload the modules it lacks by content hash, then switch a worker to the new version atomically and without dropping a request. A `midgard.json` file is the same deploy, submitted at startup. The binary replaces the Elixir platform's engine half (`Libbeam.Engine` driving `libbeam_host.cpp` over a Port, `Deployments`, `Shipment` and the worker routes in `Router`). Building stays in Elixir (Packer, the `mix midgard.*` tasks), and so does everything about accounts. The local tooling and the production platform make the same calls to the same binary.

## Motivation

Running a worker today means running the platform: an Elixir release that owns a libbeam Engine through a C++ helper and a Port protocol (`apps/libbeam_elixir/native/libbeam_host.cpp`). That design was right for a prototype and is now in the way:

- **It's hard to spin up.** Serving a worker needs Erlang, Elixir, the umbrella's deps, a hand-linked native helper (`native/build.sh` needs a libbeam checkout in `LIBBEAM_SOURCE`) and a workspace directory. The runtime image (`deploy/runtime/Dockerfile`) builds libbeam, Elixir from source and the whole umbrella, and runs `mix run --no-halt`.
- **Local isn't production.** `mix midgard.test` drives its own Engine through `Libbeam.Engine`; the site runs the platform container; nothing runs a worker the way production will except production.
- **The host polls.** `libbeam_host.cpp` checks its calls, then sleeps 2 ms in `poll(2)`, because the C++ API had no way to say a call settled. Every request pays up to 2 ms, and an idle host wakes 500 times a second.
- **You can't update a worker in place** (RFD0004 lists this first). A deploy loads a new Isolate under a new slug; nothing swaps a running worker to a new version.
- **Every deploy uploads everything.** A Hello World Elixir worker is 210 modules and 1.6 MB, nearly all of it Elixir and Jason, identical between deploys.

libbeam is now an engine with a C API and a settled callback (libbeam RFD0004). This RFD builds the runtime on it.

## Goals

- One self-contained binary: `midgard serve [midgard.json]`. No Erlang or Elixir on the machine that runs workers.
- A control API that is the only way to change what runs. The config file is "submit these at startup".
- Deploys by content hash: send the manifest, upload only missing modules, switch atomically. Redeploying the same thing is a no-op.
- No request dropped by a deploy: the old version finishes what it started, then is reclaimed.
- A version that can't load or can't answer a request never receives traffic.
- No polling: the Engine thread sleeps until a call settles, a command arrives or a deadline passes.
- A worker whose Isolate closes (libbeam closes one when a process that escaped its call hits a limit) comes back without a redeploy.
- The same binary and calls for `mix midgard.dev`, `mix midgard.test` and the platform.

## Non-goals

- **Building.** The binary never compiles; it runs packed `.midgard` artifacts. Packer stays in Elixir (Rebar3 and Gleam projects already go through it).
- **Accounts, domains, the dashboard and DNS.** These stay in the platform (RFD0004).
- **Multi-tenancy.** libbeam is not a security boundary (its README says so). Run one binary per tenant or trust domain.
- **Durable state.** A restarted binary is empty until it is told what to run; the platform is the source of truth. The site already works this way: its `NativeRuntime` Durable Object re-submits saved shipments to every new container.
- **TLS, HTTP/2 and host routing.** Traffic sockets speak HTTP/1.1 behind an edge that terminates TLS and picks the worker.
- **Bindings between workers, secrets and triggers** in this stage. They are designed below and come next.

## Guide-level explanation

### Running a worker

Pack a worker as today, then point the binary at it:

```json
{
  "compatibilityDate": "2026-11-29",
  "workers": {
    "hello": { "artifact": "./hello_worker.midgard", "limits": { "memoryMib": 64 } }
  },
  "sockets": [{ "address": "127.0.0.1:8080", "worker": "hello" }]
}
```

```console
$ midgard serve midgard.json
INFO midgard::engine: deployed worker=hello version=8b7df5a64a05 result=Created modules=210 bytes=1621096 load_ms="893.8"
INFO midgard::serve: listening address=127.0.0.1:8080 worker=hello
{"control":null,"midgard":"0.1.0","ready":true,"sockets":[{"address":"127.0.0.1:8080","worker":"hello"}]}
$ curl 'http://127.0.0.1:8080/hello?name=Joe'
Hello, Joe!
```

Logs go to stderr. Once every socket is listening, stdout gets one JSON line with the bound addresses (port 0 picks a free port), so tools can wait for it instead of guessing.

`midgard check midgard.json` does everything `serve` does short of listening: it parses the config, verifies every artifact's hashes, loads each version into a throwaway Engine and answers one probe request. It belongs in CI and in Dockerfiles.

### Deploying through the control API

The control API is off unless asked for, and never shares a socket with traffic:

```console
$ midgard serve --control unix:/tmp/midgard.sock
$ midgard serve --control 127.0.0.1:9000   # needs MIDGARD_CONTROL_TOKEN
```

A deploy is a `PUT` of the worker's manifest. The runtime answers with the modules it lacks; the client uploads those and repeats the `PUT`:

```console
PUT /v1/workers/hello      {"manifest": {...}, "limits": {"memoryMib": 64}}
409 {"error": {"code": "missing_modules", "missing": ["0c5b…", "9e1a…"]}}
PUT /v1/modules/0c5b…      <BEAM bytes>
PUT /v1/modules/9e1a…      <BEAM bytes>
PUT /v1/workers/hello      {"manifest": {...}, "limits": {"memoryMib": 64}}
201 {"result": "created", "name": "hello", "version": "6f1c…e2", ...}
```

The next deploy of the same worker after a one-line change uploads one module. A deploy of an identical version answers `200 {"result": "unchanged"}` at once.

### From Elixir

`mix midgard.dev` builds, writes `_build/midgard/midgard.json`, starts `midgard serve` with a control socket under `_build/midgard/`, and re-submits on every change. `mix midgard.test` starts it with virtual time and calls test functions through `POST /v1/workers/{name}/call/{module}/{function}`, advancing the clock through `POST /v1/workers/{name}/time`. `mix midgard.deploy` sends the same deploys to the platform, which forwards them to the binary that owns the worker.

### The container

```dockerfile
FROM debian:trixie-slim
COPY midgard /usr/local/bin/midgard
COPY build/ /app/
RUN ["midgard", "check", "/app/midgard.json"]
CMD ["midgard", "serve", "/app/midgard.json"]
```

Artifacts carry their whole module closure, so the image needs no Erlang.

### Diagram

```mermaid
flowchart LR
  subgraph tokio[tokio runtime]
    T[traffic sockets] -->|request frame| H[EngineHandle]
    C[control API] -->|deploy, remove, call, time| H
    C --> S[(module store)]
  end
  H -->|command + unpark| E[Engine thread]
  E -->|libbeam C API| L[libbeam Engine]
  L -. settled callback: unpark .-> E
  E -->|oneshot reply| T
  E -->|oneshot reply| C
```

## Reference-level explanation

### Architecture and boundaries

The runtime lives in the midgard repo under `runtime/`, a Cargo workspace:

- **`libbeam-sys`** declares libbeam's C API (`libbeam.h`, `LIBBEAM_C_API_VERSION` 1) by hand and links a `//libbeam:dist` directory named by `LIBBEAM_DIST`. `scripts/libbeam.sh` builds one from the libbeam in this repository (RFD0008); it was a revision pinned in `runtime/LIBBEAM_REVISION` until libbeam moved here.
- **`libbeam`** is the safe API: `Engine`, `Isolate`, `Call` and `Reclamation` own their handles, and none of them is `Send`, because libbeam takes calls only on the Engine's control thread. It refuses a library whose `libbeam_c_api_version()` differs from the header it was written against.
- **`midgard`** is the binary.

Inside the binary, one thread owns libbeam and tokio owns everything else:

- **The Engine thread** creates the Engine, so it is the control thread. It owns every Isolate, call and reclamation, the deployments table and the per-worker queues. It takes commands from a channel and sleeps in `thread::park_timeout`. Three things unpark it: a command (the sender unparks it after sending), the settled callback (libbeam calls it from a worker), and the earliest deadline it is tracking. `park` keeps one token, so a wake that comes between the last check and the park isn't lost.
- **Traffic sockets** (hyper, HTTP/1.1) turn each request into a `midgard.bytes.v1` frame, send it to the Engine thread and await the reply on a oneshot channel.
- **The control API** (hyper, HTTP/1.1 + JSON, over a Unix socket or TCP) parses and checks requests, keeps the module store and sends deploys to the Engine thread.
- **The module store** maps a module's SHA-256 to its bytes, in memory.

Nothing else in the process calls libbeam.

### Data model and interfaces

**Names.** Worker names match `[a-z][a-z0-9_-]{0,62}`. Module and function names follow the artifact contract (RFD0002): `Elixir.`-prefixed aliases or Erlang atoms, and `[a-z_][a-z0-9_]*` entry functions.

**Artifacts and manifests.** An artifact is Packer's `.midgard/` directory (RFD0002, RFD0003): exactly `manifest.json` and `modules/`. The runtime checks a manifest as `Shipment.read/1` does: format `midgard.beam` version 1 or 2, an arity-one entrypoint whose module the application owns, protocol `midgard.bytes.v1` or `raw.bytes.v1`, 1–512 sorted unique modules of at most 2,000,000 bytes and 32,000,000 bytes together, each with its size and SHA-256. Reading a directory also rejects symlinks and undeclared files, and checks every module's size and hash.

**Versions.** A version's ID is the SHA-256 of what runs: the entrypoint and each module's name and hash. Compiler metadata doesn't change it, so two builds of the same code are the same version. A deploy is unchanged when the version and the worker's settings (limits, clock) both match the live one.

**`midgard.json`** (schema version 1) is parsed strictly: unknown fields are errors, and the binary names the field.

| Field | Meaning |
| --- | --- |
| `compatibilityDate` | Required, `YYYY-MM-DD`. Pins runtime semantics; a binary refuses dates after its own. |
| `workers.<name>.artifact` | Path to a `.midgard` directory, relative to the config file. |
| `workers.<name>.limits.memoryMib` | Accounted memory for the worker's Isolate. |
| `workers.<name>.limits.workUnits` | libbeam work units per invocation. |
| `workers.<name>.limits.requestTimeoutMs` | Wall-clock deadline per request; the runtime cancels the call. Default 10,000. |
| `workers.<name>.limits.maxQueued` | Requests waiting for the Isolate's 64 call slots. Default 1,024. |
| `workers.<name>.clock` | `{"mode": "real"}` (default) or `{"mode": "virtual", "epochMs": n, "autoAdvance": bool}`. |
| `sockets[].address` | `host:port` to listen on. |
| `sockets[].worker` | The worker that socket serves. |

Limits are in user units and translated to libbeam's: MiB to bytes. There is no `cpuMs` yet, because libbeam counts work units, not time, and no calibration ties the two together.

**Control API** (`/v1`, JSON in camelCase, errors as `{"error": {"code", "message", ...}}`):

| Request | Result |
| --- | --- |
| `GET /v1/status` | Runtime version, libbeam C API version, compatibility date, uptime, Engine threads, worker count. |
| `GET /v1/workers` | Every worker's status. |
| `GET /v1/workers/{name}` | One worker: version, entrypoint, module count and bytes, limits, clock, request counters, in-flight and queued calls, memory, versions still draining. |
| `PUT /v1/workers/{name}` | Deploy `{"manifest", "limits"?, "clock"?}`. `201 created`, `200 replaced` or `200 unchanged`; `409 missing_modules` with the hashes to upload; `422` when the manifest is invalid, the load fails or the probe fails, with libbeam's diagnostic. |
| `DELETE /v1/workers/{name}` | `204`, or `404`. In-flight requests finish first. |
| `PUT /v1/modules/{sha256}` | Upload BEAM bytes. `201`, or `200` when already stored; `400` when the bytes don't hash to the name. |
| `POST /v1/workers/{name}/call/{module}/{function}` | Invoke any binary arity-one function of the live version with the request body; the result is the response body. For test runners and tools. |
| `POST /v1/workers/{name}/time` | `{"advanceMs": n}` moves a virtual clock forward. |

**Traffic.** A socket serves one worker. For `midgard.bytes.v1`, the request becomes a frame within the protocol's limits (method 1–16 uppercase letters, path up to 2,048 bytes, query up to 2,048, up to 32 headers of up to 8,192 bytes in all, body up to 32 KiB); a request outside them gets `400` or `413` without reaching the worker. The response frame's status and body become the HTTP response, as `text/plain; charset=utf-8` (the protocol has no response headers yet). For `raw.bytes.v1`, a `POST` body is the input and the output comes back as `application/octet-stream`. Failures map to `502` (the call raised or returned something that isn't a response frame), `503` (no live version, the queue is full, or the worker is restarting) and `504` (deadline). Every response carries `x-midgard-request-id`, which the logs repeat.

### Lifecycle and failure semantics

**Deploy.** The Engine thread creates an Isolate with the worker's limits and clock and loads the whole module group atomically. If libbeam refuses it, the Isolate is reclaimed and the deploy fails with the loader's report; the live version, if any, keeps serving. For `midgard.bytes.v1` workers, the runtime then starts the Isolate with a probe: `GET /` with the header `x-midgard-probe: 1`. Any response frame passes, whatever its status, because the probe asks whether the version runs, not whether `/` succeeds. A probe that raises, hits a limit, returns anything other than a response frame or misses its deadline fails the deploy the same way. Loading alone doesn't prove a version can run: libbeam admits a module that calls a module the group lacks, which raises `undef` when called, as in OTP, and some code fails only when it runs. The probe is a real request rather than an empty frame because the SDKs reject an empty frame before routing, so an empty frame never reaches the code that builds a response; Elixir's consolidated protocols once failed every request that way and still answered an empty one. A `raw.bytes.v1` worker has no safe probe; its first request starts it. Deploys of one worker run one at a time, in arrival order; other workers keep serving throughout.

**Switch and drain.** A successful deploy replaces the live version in one step on the Engine thread, so every request sees either the old version or the new one. The old version keeps its in-flight calls and gets no new ones; when its last call settles, it is stopped and reclaimed in the background. Every call has a deadline, so draining ends.

**Requests.** libbeam admits a call while the Isolate has fewer than 64 outstanding and under 1 MiB of reserved payload. Each call reserves 64 KiB for its result, so about 15 calls fit at once today. A request libbeam can't admit yet waits in the worker's FIFO queue, up to `maxQueued`, then gets `503`. A call past its deadline is cancelled and answered `504`. A request whose client has gone is cancelled the next time the Engine thread wakes.

**Restart.** A call that exceeds its memory or work limit fails alone, and the Isolate keeps serving. A process that escaped its call (it registered a name or messaged another process family) and then exceeds a limit makes libbeam close the whole Isolate. The runtime notices when a call is refused or fails as closed, lets the Isolate's other calls settle and re-creates it from the same modules, at most once a second. Requests wait in the queue meanwhile. A deploy replaces a closed version like any other.

**Remove.** The worker leaves the table at once (new requests get `503`), then drains like a replaced version.

**Shutdown.** `SIGINT` or `SIGTERM` closes the listeners, lets in-flight requests finish (bounded by their deadlines), stops every Isolate, waits for reclamation and shuts the Engine down. A second signal exits at once.

**Startup.** `serve` with a config deploys every worker before opening any socket, and exits non-zero if one fails, so a broken config never serves half its workers.

### Invariants

- Only the Engine thread calls libbeam. The handle types aren't `Send`, so the compiler holds this.
- A request is admitted to exactly one version, and every admitted request is answered exactly once: with the result, an error, or a deadline.
- A version receives traffic only after its modules loaded and, for `midgard.bytes.v1`, its probe answered with a response frame.
- A module is stored only under the SHA-256 of its bytes; a deploy loads exactly the bytes its manifest names.
- An Isolate is stopped only when it has no in-flight call or is being shut down, and a stopped Isolate's handles live until its reclamation completes.
- The Engine thread never sleeps while a call it could observe has settled: it polls after every wake and after its own cancels, stops and deletes, which libbeam doesn't announce.

### Compatibility and migration

Artifacts don't change; the runtime reads today's `.midgard` directories, and `PUT /v1/workers` takes today's manifest. The shipment upload wire format (`application/vnd.midgard.shipment.v1`) is replaced by content-hash uploads in the control API. The migration, in stages:

1. **This RFD:** the binary, `midgard.json`, the control API, and its tests against real Erlang, Elixir and Gleam artifacts.
2. **Tooling:** a small Elixir control-API client replaces `Libbeam.Engine`/`Isolate` and the Port protocol; `mix midgard.test` and a new `mix midgard.dev` run against the binary; `midgard.exs` (a `Midgard.Project` module whose `project/0` returns keyword lists, like `mix.exs`) compiles to `midgard.json`.
3. **Platform:** the runtime image becomes the binary; the platform's Router, Deployments and Shipment give way to control-API calls; `libbeam_host.cpp`, `native/build.sh` and the Port protocol are deleted.

### Security, privacy, and observability

Deploying is running code, so the control API is as privileged as the process. It is off by default. On a Unix socket, the socket file is created mode 0600 and its directory decides who may connect. On TCP, every request needs `Authorization: Bearer <token>`, with the token from `MIDGARD_CONTROL_TOKEN` or `--control-token-file`, at least 32 bytes, compared in constant time; the binary refuses to start a TCP control listener without one. Traffic sockets can't reach the control API.

Traffic is untrusted input: request heads are bounded and time out (`header_read_timeout`), bodies are read up to the protocol's limit, and frames are built only from checked fields. Error responses don't include libbeam diagnostics, which can contain worker internals; the logs do, keyed by request ID.

Logs are `tracing` events on stderr, as text or JSON (`--log-format`), filtered by `MIDGARD_LOG`. Lifecycle events (deploys, drains, restarts, listeners) log at `info`; each request logs once under the `midgard::access` target with worker, version, method, path, status and duration. `GET /v1/workers` exposes the counters.

### Rollout and validation

- Unit tests for the frame codec (against the Elixir codec's limits), manifest and config parsing, and name checks.
- Integration tests that compile Erlang workers with `erlc` and drive a real runtime through its sockets and control API: serving a config, content-hash deploys (missing modules, unchanged, replaced, removed), load and probe failures, worker failures and deadlines, queueing past what an Isolate admits, a closed Isolate coming back, virtual time, raw workers, control-API auth, the Unix control socket, and shutdown finishing in-flight requests.
- End-to-end runs against the packed Erlang, Gleam and Elixir examples.
- The libbeam crate's tests drive the C API, including settled wake-ups, on every platform libbeam supports.

Rollback is per stage: until stage 3 deletes it, the Elixir platform keeps working unchanged.

## Drawbacks

- **One control thread.** Every call passes through the Engine thread, and each wake polls every pending call, because the settled callback doesn't say which settled. This is cheap at today's scale and is the first thing to measure.
- **Loading blocks the Engine thread.** libbeam loads a module group synchronously on the control thread, so a deploy delays every worker's requests while it loads: about a second for the 210-module Elixir Hello World, several for an 18.8 MB worker, mostly in the verifier's dataflow (`propagate`, `verify_flow`). Reclaiming that worker takes seconds of a libbeam worker thread, mostly scanning the allocator's block list (`beam_alloc_domain_release`). Both are libbeam work: a faster verifier and release, and a load that can run off the control thread.
- **About 15 concurrent calls per Isolate.** Workers that wait (timers, receives) can't take more requests at once than libbeam admits; the rest queue. Reserving result space when a result is produced, rather than at admission, is libbeam work.
- **A second language.** Midgard gains Rust next to Elixir, C++ and TypeScript.
- **One Isolate per worker.** A worker uses at most one Engine worker thread at a time. Pooling Isolates would change semantics for workers that keep processes between requests, so it waits for an explicit opt-in.

## Rationale and alternatives

### Proposed design

The runtime is almost all I/O, sockets, parsing and bookkeeping around one libbeam Engine: tokio, hyper and serde are the best tools for that job, and memory safety matters on the network-facing side. workerd made the same split (its new CLI, deploy and cluster code is Rust around a C++ engine). Rust also forces the libbeam threading rule into the types.

Push deploys over an API, rather than a config file and a restart, suit the BEAM: a worker can switch versions in place, and a restart would drop every Isolate. Making the API the only primitive keeps one code path: the config file is applied through it.

### Simpler or narrower approach

Keep the Elixir platform and replace only `libbeam_host.cpp`'s polling with the settled callback. That fixes the 2 ms tax and nothing else: serving still needs the Elixir toolchain, local and production still differ, and Elixir can't call the C API without a NIF, which would put libbeam's worker threads inside the BEAM VM.

### Other alternatives considered

- **C++ binary in the libbeam repo.** One repo for engine and runtime, but the runtime is mostly networking we would write ourselves (`hello_worker_http/bridge.cpp` is a toy server), and the contract with Elixir tooling would be split across two repos.
- **workerd's model, config plus restart.** Simpler, but every deploy drops every Isolate and its in-flight requests, and the platform already re-submits shipments over HTTP.
- **Bindings via `cxx` instead of a C API.** Ties libbeam's API to one language; a C ABI serves Rust, Go, Zig and Python alike.

### Do nothing

Midgard stays a platform you run rather than a binary you start, and each new user or environment pays the Elixir-toolchain tax.

## Prior art

- **workerd** (`src/workerd/server/`): `workerd serve <config>` with sockets bound to services, strict Cap'n Proto config, compatibility dates, and a Rust CLI (`server/cli/`). Its cluster mode (`workerd deploy` writes a catalog that `serve` reads once at startup) needs a restart per deploy; this RFD departs there.
- **`@cloudflare/config`** (workers-sdk `packages/config`): typed bindings, triggers that belong to workers, limits in user units. `midgard.exs` borrows these.
- **Wasmtime's C API**: opaque handles and owned error objects, the model for libbeam's C API.
- **The BEAM's code loading**: two versions of a module can coexist while old processes finish; the drain here is the same idea one level up.

## Unresolved questions

### Before acceptance

- Should `midgard.json` keep one socket per worker, or also route by `Host` like the site does?

### During implementation

- The default request timeout and queue bound.
- The restart backoff and whether it should grow.

### Out of scope

- Bindings between workers. libbeam's `expose`/`bind` must happen before an Isolate starts, so replacing a worker re-creates every worker bound to it, in dependency order.
- Secrets as references resolved at startup, and cron triggers.
- Pooling Isolates, a `cpuMs` limit, response headers and streaming in the worker protocol.

## Future possibilities

- `midgard serve --watch`, re-applying the config when an artifact changes, for Erlang and Gleam projects without Mix.
- A fleet: the platform places workers on many binaries through the same API.
- Prometheus metrics on the control listener.
- A JSON Schema for `midgard.json`, generated from the Rust types and checked by `midgard.exs`.
