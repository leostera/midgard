# Erlang workers

Bring your Erlang worker to Midgard as a standalone rebar3 application, or as Erlang modules in a Mix project. Packing collects its compiled BEAMs and dependencies into a versioned artifact, keeping their module names. Write a binary entrypoint in Erlang, or call Erlang modules from an Elixir `Midgard.Worker` handler. The `midgard_erlang` SDK provides request and response records, `midgard.bytes.v1` decoding and encoding, and `midgard:serve/2`; route matching and response content stay in your Erlang worker.

## Standalone rebar3 projects

Declare the SDK and the plugin in `rebar.config`, and name the entry module:

```erlang
{deps, [{midgard, "0.6.0", {pkg, midgard_erlang}}]}.
{project_plugins, [{rebar3_midgard, "0.6.0"}]}.
{midgard, [{version, "0.6"}, {entry, my_worker}]}.
```

Then `rebar3 midgard dev` serves the worker on http://127.0.0.1:8080 and reloads it every time you save, and `rebar3 midgard deploy` puts it online. The plugin runs the `midgard` binary, which it downloads the first time, at the version `{version, ...}` pins; no Elixir is needed. `rebar3 midgard pack` writes the artifact without deploying it.

Export the named arity-one function to accept and return bounded binaries. The simplest entrypoint is `handle(Input) -> midgard:serve(Input, fun handle_request/1).`, which decodes the `midgard.bytes.v1` request into a `#midgard_request{}` and encodes the `#midgard_response{}` your handler returns. The [example](../examples/erlang_worker/README.md) implements `GET /`, `GET /hello` and `GET /hello/:name` this way. Packing reads the compiled `.app` files to collect one application and its dependencies. Commit `rebar.lock` to lock the full dependency graph.

## Mixed Mix projects

Put Erlang sources in `src/**/*.erl` and Elixir sources in `lib/**/*.ex`, and name the entry in `midgard.exs`. `mix midgard.dev` and `mix midgard.deploy` pack the worker and its Erlang helpers together. [MixedWorker](../examples/mixed_worker/README.md) demonstrates this; the [to-do example](../examples/todo/README.md) lets you try an Elixir and Erlang worker with a browser UI on ordinary OTP.

## Runtime status

Every pack is loaded into libbeam and probed before it's written or deployed, so a worker that can't run there stops at your desk. A deploy returns an immutable route: open it, or append `/hello/joe`, and the host forwards the HTTP-shaped binary request to the Erlang Isolate and returns the status and body it produces as `text/plain`. This doesn't grant OTP services such as `gen_server` inside libbeam, and one example running doesn't prove another dependency closure runs. Workers that want opaque binary input and output can use the lower-level `raw.bytes.v1` contract instead.
