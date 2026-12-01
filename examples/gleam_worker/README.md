# Gleam worker

An Erlang-target Gleam project that uses the `midgard_gleam` SDK from Hex. `gleam_worker.handle/1` passes each request to `midgard.serve`, which decodes the `midgard.bytes.v1` frame, calls `handle_request`, and encodes the `midgard.Response`. The worker runs in libbeam, not an Erlang web server.

| Request | Response |
| --- | --- |
| `GET /` | `Hello Joe!` |
| `GET /hello` | `hello, world!` |
| `GET /hello/joe` | `hello, joe!` |
| anything else | 404 |

[Try the deployed Gleam example](https://gleam-worker-553f63ed27a67575.midgard.leostera.dev/).

> Midgard is a tech demo. It requires OTP 29.

## Run it

Install the `midgard` binary ([how](../../README.md#run-workers-yourself)), then from this directory:

```sh
midgard dev
midgard deploy
```

`midgard dev` builds the project with `gleam export erlang-shipment`, serves the worker on http://127.0.0.1:8080 and reloads it every time you save. `midgard deploy` builds, packs and checks it, puts it online and prints its URL. No Elixir is needed. The same works in a project you start with `gleam new` and `gleam add midgard_gleam`.

Packing includes only the production modules the `.app` files declare, and refuses native code in the project or its packages. Each deploy prints a new, immutable Worker URL, and the platform checks and admits the exact modules it receives; this example running doesn't guarantee that another Gleam project's dependencies run in libbeam.
