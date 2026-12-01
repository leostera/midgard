# libbeam in a Durable Object

An experiment (branch `exp/libbeam-durable-object`): one libbeam Isolate,
compiled to WebAssembly, living in a Cloudflare Durable Object and serving a
midgard worker. Every HTTP request becomes a `midgard.bytes.v1` frame, a call
into the Isolate, and a response.

**It works.** Deployed to `lostera-individual-account` (behind Access), the
Worker answered its once-a-minute self-check correctly 76 times out of 76.
It runs what a Worker makes hard: processes that wait on timers, calls side by
side in one Isolate, and two requests talking through processes. And Erlang
code uses the Durable Object's SQLite database through `midgard_sqlite`
(midgard RFD0012), which libbeam binds to the host's functions (libbeam
RFD0005): a count kept there goes on where it was after the Isolate is gone.

## What runs

- **libbeam, built for wasm64 with Emscripten**: 720 KB of wasm, 250 KB
  gzipped; the Worker starts in 4 ms. libbeam needs 64-bit words and pointers,
  so it is wasm64 (memory64), with wasm exceptions for its C++ API.
- **Host-driven libbeam** (`BEAM_HOST_DRIVEN`, set on its own for Emscripten
  without threads): the Engine starts no threads; a wait on a call runs the
  scheduler on the caller's thread instead, every process in the Isolate.
- **`native/isolate.c`**: what JavaScript sees of libbeam. `md_boot` loads a
  midgard shipment (what `midgard deploy` uploads); `md_call` starts a call;
  `md_wait` runs the Isolate until it settles, or answers `MD_PENDING` when
  nothing can run until time passes; `md_next_timer` says how long that is.
- **`src/isolate.ts`**: calls into the Isolate, side by side. Time doesn't pass
  while a Worker runs code, so while every call waits, it steps out to the
  event loop (`setTimeout`) until the next timer or call deadline, then runs
  the Isolate again. Calls fail after 10 s, as midgard's do.
- **`src/index.ts`**: the Worker frames each request (`src/frames.ts`, the
  same limits as `runtime/crates/midgard/src/protocol.rs`) and hands it to the
  Durable Object named after the worker, which boots the Isolate from the
  bundled shipment when it starts and keeps it in memory.
- **`worker/`**: the worker it serves: `examples/erlang_worker`'s routes, plus
  `/sleep/MS`, `/later` (`erlang:send_after`), `/relay` (two processes),
  `/wait/NAME` and `/say/NAME/TEXT` (two requests meet), and `/forever`.
  Then SQLite: `/visits` (a count), `POST /notes` and `GET /notes`,
  `/sql/values` (every kind of value there and back), `/sql/rollback` (a
  failing statement undoes its transaction) and `/sql/pid` (badarg).
- **SQLite from Erlang**: `midgard_sqlite` (`packages/erlang`) is an
  ordinary NIF stub module. The shim adds a native library for it to the
  Isolate before loading (`libbeam_isolate_add_natives`), so libbeam binds its
  exports to functions that forward their arguments, in external term format,
  to JavaScript (`md_native`, answered through `md_answer`).
  `src/sqlite.ts` runs them on `ctx.storage.sql` and `transactionSync`, and
  `src/etf.ts` encodes and decodes the terms. The calls are synchronous, inside
  the Isolate's turn, so the turn's writes commit together and no response
  leaves before they are durable.

## What we learned

| | |
|---|---|
| Boot, 2-module worker | 15 ms; 236 KB in the Isolate, 1 MB at peak; 16 MB wasm instance |
| Boot, 184-module worker (`io_lib`) | 2.6 s natively; 71 MB in the Isolate, **176 MB at peak** |
| Production call (cron → Durable Object) | 115 ms wall p50, 458 ms max; ≤ 42 ms CPU |
| Timers | on time, plus 3–15 ms |

- **Memory is the wall.** A Durable Object has 128 MB for everything; the
  wasm heap is capped at 96 MB here, and a wasm heap never shrinks, so what
  counts is the peak while loading. See the Elixir worker below.
- **The Isolate is lost between requests a minute apart.** In production,
  every self-check started a fresh Durable Object and booted again: Cloudflare
  hibernates an idle object after 10 seconds. What must outlive that goes in
  SQLite.
- **Background processes run only while a call waits.** No call, no scheduler:
  a process left running after its response continues with the next request.
- **One Isolate takes 64 calls at once** (libbeam's limit); beyond that a call
  fails at once.

## An Elixir worker

`examples/hello_worker` (Jason, URI, the midgard SDK) runs in wasm64 as it
does natively, at the same speed, but doesn't fit a Durable Object yet:

| `hello_worker` | Modules | BEAM | Boot | In the Isolate | Peak (load) |
|---|---|---|---|---|---|
| As packed today | 443 | 7.5 MB | 4.0 s | 118 MB | 224 MB |
| Shaken by function | 182 | 2.3 MB | 1.2 s | 35 MB | 142 MB |

- **Shaking has to follow functions, not modules.** Elixir code imports the
  compilers for error paths a request never takes (`request.query_string`
  calls into `elixir_erl_pass` only if `request` isn't a map; `Jason` reaches
  `elixir_module` through `Kernel.Utils`), so following imports keeps 354 of
  the 443 modules. Following calls from the entrypoint keeps 182, and every
  route still answers. `scripts/reach.escript` writes such an artifact; it
  also keeps what external fun literals name, which libbeam needs at load.
  It's an estimate of RFD0007 phase 3, not a sound shaker: names computed at
  run time aren't followed.
- **The load peaks at four times what it keeps,** for every worker measured
  (1 MB for 236 KB, 142 MB for 35 MB, 224 MB for 118 MB). Loading in smaller
  batches lowers it by a tenth at most, and breaks calls between modules in
  different batches. Shaken and with a load that peaks near what it keeps,
  `hello_worker` would fit.

## libbeam changes

All small, and none change a threaded build's behavior:

- Native libraries (libbeam RFD0005, synchronous only): a host adds a
  library for one NIF stub module to an Isolate before loading
  (`libbeam_isolate_add_natives`, `Isolate::add_natives`). The module is
  bound at load instead of running `on_load`; each export the library defines
  calls the host's function through one BIF, `beam_bif_native_call`
  (`core/native.c`), and the others stay unavailable, as a denied NIF
  module's are. Tested in threaded builds by `tests/c_api_native_test.c`.

- `BEAM_HOST_DRIVEN` (`core/platform.h`, `engine.c`, `executor.c`,
  `world.c`): one worker, never a thread; `beam_executor_run_inline` runs one
  turn of its loop, and a host's wait calls it instead of sleeping.
- `libbeam_engine_next_timer` / `Engine::next_timer_ns`: nanoseconds until
  the earliest timer an Isolate waits on.
- `Call::wait_until` times out at once in a host-driven build, rather than
  spinning on a deadline only time passing could reach.
- `bif_numeric.c`, `bit_float.c`: no `FENV_ACCESS` pragma on wasm, which has
  one rounding mode.

## Running it

Needs Emscripten (`brew install emscripten`), rebar3, and a `midgard` binary.

```sh
npm install
npm run wasm                                # libbeam → src/generated/libbeam.{mjs,wasm}
MIDGARD=path/to/midgard npm run worker      # worker/ → src/generated/worker.bin
npm run smoke                               # the wasm Isolate in Node
npm run native && .build/native/smoke src/generated/worker.bin do_worker handle /relay 'POST /hello/joe hi'
npm run dev                                 # then, in another shell:
npm run check                               # every route, against cf dev
npm run deploy -- --profile lostera         # midgard-libbeam-do.lostera.me.cloudflare.dev
CF_ACCESS_TOKEN=$(cloudflared access token -app=https://midgard-libbeam-do.lostera.me.cloudflare.dev) \
  node scripts/check.mjs https://midgard-libbeam-do.lostera.me.cloudflare.dev
```

`npm run smoke` and the native smoke have no SQLite: there, `midgard_sqlite`
raises `native_error` or `unavailable`.

To try another worker, pack it with `midgard pack`, then:

```sh
escript scripts/reach.escript APP.midgard SHAKEN.midgard functions   # optional
node scripts/shipment.mjs SHAKEN.midgard /tmp/app.bin
MD_MEMORY_MIB=1024 .build/native/smoke /tmp/app.bin Elixir.App __midgard_call__ /hello
MAXIMUM_MEMORY=512MB npm run wasm                                     # a bigger heap, for Node only
SHIPMENT=/tmp/app.bin MEMORY_MIB=1024 node scripts/smoke.ts /hello
```

To tear down: delete the Worker `midgard-exp-libbeam-do` (its Durable Object
namespace `BeamIsolate` goes with it).
