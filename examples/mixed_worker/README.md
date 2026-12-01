# Minimal mixed Mix fixture

`MixedWorker.__midgard_call__/1` (Elixir) calls `:mixed_helper.echo/1` (Erlang from `src/mixed_helper.erl`). This is a raw binary fixture, not an HTTP request handler.

```sh
mix deps.get
mix test
mix midgard.build
```

`midgard.exs` names `MixedWorker` as the entry and `raw.bytes.v1` as its protocol. `mix midgard.build` writes `mixed_worker.midgard/`, holding both modules under `mixed_worker`, and loads it into libbeam to check it.
