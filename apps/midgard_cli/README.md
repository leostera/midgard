# midgard_cli

Create, serve and deploy Midgard workers from Mix.

```sh
mix archive.install hex midgard_cli
mix midgard.new hello_worker
cd hello_worker
mix deps.get
mix test
mix midgard.dev       # serves it on http://127.0.0.1:8080 and reloads it on every save
mix midgard.deploy    # puts it online and prints its URL
```

> Midgard is a tech demo. Elixir workers need OTP 29 and a recent build of Elixir `main`; see the [toolchain instructions](https://github.com/leostera/midgard#elixir).

## Tasks

| Task | Does |
| --- | --- |
| `mix midgard.new NAME` | Creates a worker project: a worker, its tests and `midgard.exs` |
| `mix midgard.dev` | Serves the worker and reloads it every time you save |
| `mix midgard.build` | Compiles and packs the worker into `APP.midgard/`, checked in libbeam |
| `mix midgard.deploy` | Builds, checks and deploys the worker, and prints its URL |
| `mix midgard.login`, `mix midgard.logout` | Signs this machine in to the hosted platform, and out |
| `mix midgard.install` | Downloads the binary ahead of time, as for a CI image |

Every task but `mix midgard.new` runs the `midgard` binary that the project's `midgard.exs` pins:

```elixir
defmodule HelloWorker.Midgard do
  use Midgard.Project

  def project do
    [
      midgard: "0.6",
      workers: [hello_worker: [entry: HelloWorker]]
    ]
  end
end
```

The first task that needs it downloads it from the GitHub release, checks it against the release's `SHA256SUMS` and caches it. So everyone on a project runs the same binary, whichever archive version they installed. Arguments go to the binary, as in `mix midgard.dev --listen 127.0.0.1:4000`; `mix midgard.dev --help` lists them. `MIDGARD_BIN` names a binary to run instead.
