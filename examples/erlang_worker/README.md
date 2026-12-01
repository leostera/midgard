# Erlang worker

A standalone Rebar3 application that uses the `midgard_erlang` SDK and the `rebar3_midgard` plugin from Hex. `handle/1` passes each request to `midgard:serve/2`, which decodes the `midgard.bytes.v1` frame, calls `handle_request/1`, and encodes the `#midgard_response{}`. The worker runs in libbeam, not an Erlang web server.

| Request | Response |
| --- | --- |
| `GET /` | `Hello Joe!` |
| `GET /hello` | `hello, world!` |
| `GET /hello/joe` | `hello, joe!` |
| anything else | 404 |

[Try the deployed Erlang example](https://erlang-worker-b55793b2b7009042.midgard.leostera.dev/).

> Midgard is a tech demo. It requires OTP 29.

## Run it

From this directory:

```sh
rebar3 eunit
rebar3 midgard dev
rebar3 midgard deploy
```

`rebar3 midgard dev` serves the worker on http://127.0.0.1:8080 and reloads it every time you save. `rebar3 midgard deploy` builds and checks it, puts it online and prints its URL. `rebar3 midgard pack` writes `erlang_worker.midgard/` without deploying it. No Elixir is needed.

The plugin runs the `midgard` binary, which it downloads the first time: the version `{version, "0.6"}` in `{midgard, [...]}` pins, or the plugin's own. Arguments after `--` go to the binary, as in `rebar3 midgard dev -- --listen 127.0.0.1:4000`. `rebar.config` also pins the SDK and plugin, and names the entry module, function and protocol.

In this repository, `_checkouts/` symlinks point the example at the local SDK and plugin sources, so changes can be tested before release. Until the version the plugin pins is released, set `MIDGARD_BIN` to a binary built with `cargo build --release -p midgard`. Your own projects only need the Hex dependencies in `rebar.config`.
