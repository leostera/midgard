# midgard, the runtime

One binary that packs and runs Elixir, Erlang and Gleam workers on
[libbeam](../libbeam/README.md). It serves HTTP on its sockets
and takes deploys through a control API: send a manifest, upload the modules it
lacks by content hash, and the worker switches to the new version without
dropping a request. The design is [RFD0006](../docs/rfds/RFD0006-midgard-runtime.md);
packing is [RFD0007](../docs/rfds/RFD0007-packing-in-the-midgard-binary.md).

```console
$ midgard serve midgard.json
INFO midgard::engine: deployed worker=hello version=8b7df5a64a05 result=Created modules=210 bytes=1621096 load_ms="893.8"
INFO midgard::serve: listening address=127.0.0.1:8080 worker=hello
{"control":null,"midgard":"0.1.0","ready":true,"sockets":[{"address":"127.0.0.1:8080","worker":"hello"}]}
$ curl 'http://127.0.0.1:8080/hello?name=Joe'
Hello, Joe!
```

`midgard.json` names the packed artifacts (Packer's `.midgard/` directories) and
the sockets that serve them:

```json
{
  "compatibilityDate": "2026-11-29",
  "workers": {
    "hello": {"artifact": "./hello_worker.midgard", "limits": {"memoryMib": 256, "requestTimeoutMs": 5000}}
  },
  "sockets": [{"address": "127.0.0.1:8080", "worker": "hello"}]
}
```

Unknown fields are errors. Each worker takes `limits` (`memoryMib`,
`workUnits`, `requestTimeoutMs`, `maxQueued`) and a `clock` (`{"mode": "real"}`,
or `{"mode": "virtual", "epochMs": 0, "autoAdvance": false}` for tests).

## Install

With Homebrew, on macOS or Linux:

```sh
brew tap leostera/midgard https://github.com/leostera/midgard
brew install leostera/midgard/midgard
```

Binaries for macOS, Linux and Windows are on the
[releases page](https://github.com/leostera/midgard/releases). Cargo builds it
from source, with a C11 and C++17 compiler:

```sh
cargo install --locked --git https://github.com/leostera/midgard midgard
```

## Commands

- `midgard serve [CONFIG]` deploys the config's workers, opens its sockets and
  serves until `SIGINT` or `SIGTERM`, then finishes open requests and exits.
  `--listen ADDRESS=WORKER` adds a socket; port 0 picks a free one, and the
  JSON line on stdout says which. `--control unix:PATH` (or `host:port` with
  `MIDGARD_CONTROL_TOKEN`) opens the control API. `--exit-on-stdin-close`
  ties the process to the tool that started it.
- `midgard check CONFIG` verifies every artifact, loads each worker into a
  throwaway Engine and probes it with `GET /`, without listening. Deploys
  probe the same way; the request carries `x-midgard-probe: 1`, and any
  response passes. Use it in CI and in
  Dockerfiles.
- `midgard pack [DIR]` packs a compiled project: Mix (`_build/$MIX_ENV/lib`,
  consolidated protocols included), rebar3 (`_build/default/lib`) or Gleam
  (`build/erlang-shipment`), or `--lib DIR` for anything else. It reads the
  `.app` and BEAM files, adds the Elixir and OTP modules they reach, strips
  debug info and docs, writes `APP.midgard`, and loads it into libbeam to check
  it. Erlang and Gleam projects need no Elixir. The entry defaults to the
  application's name (`HelloWorker` for Mix); `--entry`, `--function` and
  `--protocol` say otherwise. It doesn't shake yet, so Elixir artifacts carry
  the whole closure.

```console
$ mix compile && midgard pack
packed ./hello_worker.midgard: 443 modules, 7.4 MB (stripped from 19.3 MB), Mix project
checked: loaded in 3.9 s; Elixir.HelloWorker.__midgard_call__/1 answered
```

- `midgard dev [DIR]` builds the project with its own tool (`mix compile`,
  `rebar3 compile`, `gleam export erlang-shipment`), packs it in memory, serves
  it on `--listen` (`127.0.0.1:8080`), and does it again whenever a source
  file changes. A failed build, pack or load is printed and the last good
  version keeps serving. With `--lib DIR` it watches the BEAM files there
  instead and leaves building to you.

```console
$ midgard dev
serving gleam_worker on http://127.0.0.1:8080
watching /src/gleam_worker
built with gleam export erlang-shipment in 0.4 s
packed 2 modules, 2.6 kB in 0.0 s; 2 changed
deployed eba4c413d090 (loaded in 0.0 s)
changed src/gleam_worker.gleam
built with gleam export erlang-shipment in 0.3 s
packed 2 modules, 2.6 kB in 0.0 s; 1 changed
redeployed eba4c413d090 -> 249ab601832e (loaded in 0.0 s)
```

- `midgard deploy [DIR]` builds, packs and checks the project as `dev` and
  `pack` do, then uploads the artifact to the hosted platform and prints the
  worker's URL. Nothing is uploaded unless the artifact loads and answers its
  probe; `--no-check` skips that, and `--artifact DIR` uploads an artifact as
  it is. `--endpoint` (or `MIDGARD_ENDPOINT`) picks the platform,
  `https://midgard.leostera.dev` by default. The public platform and
  `localhost` take anonymous deploys; any other endpoint needs
  `MIDGARD_DEPLOY_TOKEN` or the sign-in saved for it. HTTPS trusts the
  system's certificates, so TLS-inspecting proxies work.

```console
$ midgard deploy --endpoint http://127.0.0.1:4000
built with gleam export erlang-shipment in 0.6 s
packed ./gleam_worker.midgard: 2 modules, 2.6 kB (stripped from 6.0 kB), Gleam project
checked: loaded in 0.0 s; gleam_worker.handle/1 answered
uploading 2 modules, 2.6 kB to http://127.0.0.1:4000
deployed gleam_worker to http://127.0.0.1:4000/run/gleam_worker/
try it: curl http://127.0.0.1:4000/run/gleam_worker/
```

- `midgard login` signs this machine in to the hosted platform. It opens the
  browser, where you authorize the machine, and saves the token to
  `credentials.json` in the user configuration directory, readable only by
  you, where `mix midgard.login` saves its own. `midgard deploy` sends it.
  `--no-browser` prints the URL instead, and `--endpoint` picks the platform.
  `midgard logout` revokes the token and forgets it.

Logs go to stderr, as text or `--log-format json`, filtered by `MIDGARD_LOG`
(for example `MIDGARD_LOG=info,midgard::access=warn` to drop per-request lines).

## Control API

| Request | Does |
| --- | --- |
| `GET /v1/status` | Runtime, libbeam and module-store facts |
| `GET /v1/workers`, `GET /v1/workers/{name}` | Versions, limits, counters, in-flight and queued calls, memory |
| `PUT /v1/workers/{name}` | Deploy `{"manifest", "limits"?, "clock"?}`; `409 missing_modules` lists the hashes to upload |
| `PUT /v1/modules/{sha256}` | Upload one BEAM file |
| `DELETE /v1/workers/{name}` | Remove a worker after its in-flight requests finish |
| `POST /v1/workers/{name}/call/{module}/{function}` | Call any binary arity-one function with the body as input |
| `POST /v1/workers/{name}/time` | `{"advanceMs": n}` for a virtual clock |

## Build and test

Cargo builds the binary and the libbeam it links statically, from this
repository's root ([RFD0009](../docs/rfds/RFD0009-cargo-builds-libbeam.md)):

```sh
cargo build --release --bin midgard       # target/release/midgard
cargo test -p midgard                     # needs OTP 29 and Elixir 1.21 on PATH
```

`runtime/scripts/smoke-elixir.sh` packs, serves and calls
[`examples/hello_worker`](../examples/hello_worker) with the Elixir on your
PATH. The [Elixir main](../.github/workflows/elixir-main.yml) workflow runs it
every night with the latest nightly Elixir.

## Layout

- [`../libbeam`](../libbeam): `libbeam-sys`, which compiles libbeam and declares its C API (`libbeam.h`) by hand.
- [`crates/libbeam`](crates/libbeam): the safe API. Handles aren't `Send`: libbeam takes calls only on the thread that created the Engine.
- [`crates/midgard`](crates/midgard): the binary. `engine.rs` is the one thread that calls libbeam; `traffic.rs` and `control.rs` are the HTTP sides; `manifest.rs`, `artifact.rs`, `config.rs` and `protocol.rs` parse what comes in. `pack/` reads BEAM, `.app` and external-term files and resolves what ships.
