# Midgard

**Serverless Elixir, Erlang, and Gleam.** Write a request handler in the language you already use, deploy it with one command, and share the URL. When you want it on your own machines, the same worker runs from a single binary.

Try it at [midgard.leostera.dev](https://midgard.leostera.dev), or call the demos in [Elixir](https://elixir-worker-55c7a1ccc4fd91b9.midgard.leostera.dev/), [Erlang](https://erlang-worker-b55793b2b7009042.midgard.leostera.dev/), and [Gleam](https://gleam-worker-553f63ed27a67575.midgard.leostera.dev/).

> [!IMPORTANT]
> **Midgard is a tech demo.** It needs OTP 29, and Elixir workers need a specific build of Elixir `main`. Deployments are public and anonymous, so read [Before you try it](#before-you-try-it) first.

## What you get

- **Live in about 15 seconds.** One command builds your worker, ships only the code it can reach, and prints a URL that answers. A hello-world worker goes from the command to a live URL in [about 15 seconds](bench/README.md).
- **A URL for every deploy.** Each deploy gets its own address, and what it serves never changes, so a link you share keeps showing what you shipped.
- **Your tools, your tests.** Build with Mix, rebar3, or Gleam, and test with `mix test` or `rebar3 eunit` like any other project.
- **Failures stay small.** Each worker has its own memory and time limits. A request that runs away fails on its own, and the worker keeps serving.
- **Run it yourself.** `midgard dev` reloads your worker on every save. `midgard serve` runs it on your servers and switches to a new version without dropping a request.

## Quickstart

Each quickstart ends with a worker that answers `GET /` with `Hello Joe!`.

### Elixir

Elixir workers must be built with the exact Elixir the demo runs. Build it once:

```sh
git clone https://github.com/elixir-lang/elixir.git /tmp/midgard-elixir
git -C /tmp/midgard-elixir checkout 13299af2b91a6aff7e430f25849f586c02b3231f
make -C /tmp/midgard-elixir compile install PREFIX=/tmp/midgard-toolchain
export PATH="/tmp/midgard-toolchain/bin:$PATH"
```

Then create, test, and deploy a worker:

```sh
mix archive.install hex midgard_cli --force
mix midgard.new hello_worker
cd hello_worker && mix deps.get
mix test
mix midgard.deploy
```

Your worker is an ordinary module in `lib/hello_worker.ex`:

```elixir
defmodule HelloWorker do
  use Midgard.Worker

  @impl true
  def handle_request(%Midgard.Request{method: "GET", path: "/"}) do
    {200, "Hello Joe!"}
  end

  # ...plus /hello and /hello/:name routes
end
```

The deploy prints its URL:

```sh
curl https://hello-worker-0123456789abcdef.midgard.leostera.dev/
```

### Gleam

You need Gleam, Elixir, and OTP 29. Gleam deploys with Midgard's Mix tools:

```sh
mix archive.install hex midgard_packer --force
mix archive.install hex midgard_cli --force

gleam new hello_worker && cd hello_worker
gleam remove gleam_stdlib
gleam add midgard_gleam@0.4.0
```

Removing `gleam_stdlib` keeps the upload to your code and the SDK. Replace `src/hello_worker.gleam` with:

```gleam
import midgard

pub fn handle(input: BitArray) -> BitArray {
  midgard.serve(input, handle_request)
}

pub fn handle_request(request: midgard.Request) -> midgard.Response {
  case request.method, request.path {
    <<"GET":utf8>>, <<"/":utf8>> -> midgard.Response(200, <<"Hello Joe!":utf8>>)
    _, _ -> midgard.Response(404, <<"Not found\n":utf8>>)
  }
}
```

Then build and deploy:

```sh
mix packer.pack --project . --gleam \
  --entry hello_worker --function handle --protocol midgard.bytes.v1
mix midgard.deploy --artifact hello_worker.midgard
```

### Erlang

You need rebar3, Elixir, and OTP 29. The `rebar3_midgard` plugin deploys with Midgard's Mix tools:

```sh
mix archive.install hex midgard_packer --force
mix archive.install hex midgard_cli --force

rebar3 new lib hello_worker && cd hello_worker
cat > rebar.config <<'EOF'
{erl_opts, [debug_info]}.
{deps, [{midgard, "0.4.0", {pkg, midgard_erlang}}]}.
{project_plugins, [{rebar3_midgard, "0.4.0"}]}.
{midgard, [{entry, hello_worker}, {function, handle},
           {protocol, "midgard.bytes.v1"}]}.
EOF
```

Replace `src/hello_worker.erl` with:

```erlang
-module(hello_worker).
-include_lib("midgard/include/midgard.hrl").
-export([handle/1]).

handle(Input) -> midgard:serve(Input, fun handle_request/1).

handle_request(#midgard_request{method = <<"GET">>, path = <<"/">>}) ->
    #midgard_response{status = 200, body = <<"Hello Joe!">>};
handle_request(_Request) ->
    #midgard_response{status = 404, body = <<"Not found\n">>}.
```

Then deploy:

```sh
rebar3 midgard deploy
```

## Run workers yourself

The `midgard` binary runs the same workers on your laptop or your servers. Install it with Homebrew, on macOS or Linux:

```sh
brew tap leostera/midgard https://github.com/leostera/midgard
brew install leostera/midgard/midgard
```

Or download it for macOS, Linux, or Windows from [the releases](https://github.com/leostera/midgard/releases), or build it with Cargo: `cargo install --locked --git https://github.com/leostera/midgard midgard`.

To develop and pack workers, it needs OTP 29, and Elixir workers need a recent build of Elixir `main`. In your project, `midgard dev` builds the worker, serves it, and reloads it every time you save:

```console
$ midgard dev
serving hello_worker on http://127.0.0.1:8080
watching /home/joe/hello_worker
built with mix compile in 1.6 s
packed 443 modules, 7.5 MB in 0.2 s; 443 changed
deployed 86b0afd3272c (loaded in 4.9 s)
$ curl http://127.0.0.1:8080/
Hello Joe!
```

If a change doesn't build, the last version that did keeps serving. To run it for real, pack it and serve it:

```sh
mix compile && midgard pack
cat > midgard.json <<'EOF'
{
  "compatibilityDate": "2026-11-29",
  "workers": {"hello": {"artifact": "hello_worker.midgard"}},
  "sockets": [{"address": "0.0.0.0:8080", "worker": "hello"}]
}
EOF
midgard serve midgard.json
```

[The runtime guide](runtime/README.md) covers limits, deploying new versions to a running server, and the control API.

## Before you try it

- **New toolchains only.** Midgard needs OTP 29. On the demo, Elixir workers also need Elixir `main` at the demo's revision, and other builds are refused before they upload.
- **Public and anonymous.** There are no accounts. Anyone with a worker's URL can call it, so don't deploy secrets or private code.
- **Deploys are permanent.** Every deploy gets a new URL, and you can't update or delete one.
- **Small, shared limits.** Uploads are capped at 24 MB, uploads and requests are rate-limited, and demos may be cleared at any time.
- **Not all of OTP.** Workers run on a new BEAM runtime, so many libraries won't run yet. Workers are checked before they run, but this isn't a hardened sandbox.
- **Your builds run on your machine.** Compilers, dependencies, and macros run with your privileges.

Found a bug or have an idea? [Open an issue](https://github.com/leostera/midgard/issues).

## Learn more

- **Write a worker:** the [Elixir API](docs/worker-request-api.md), [Erlang projects](docs/erlang-projects.md), and examples in [Elixir](examples/hello_worker/README.md), [Erlang](examples/erlang_worker/README.md), [Gleam](examples/gleam_worker/README.md), [Elixir with Erlang](examples/mixed_worker/README.md), and a [to-do app](examples/todo/README.md).
- **Package and inspect a worker:** [Packer](docs/packer.md).
- **Run workers yourself:** [the `midgard` binary](runtime/README.md).
- **How Midgard works:** [architecture, benchmarks, and design documents](docs/how-it-works.md).

The packages are on Hex, under the MIT license:

| Package | What it gives you |
| --- | --- |
| [`midgard`](https://hex.pm/packages/midgard) | The Elixir SDK: `Midgard.Worker` and the request and response structs |
| [`midgard_cli`](https://hex.pm/packages/midgard_cli) | `mix midgard.new` and `mix midgard.deploy` |
| [`midgard_packer`](https://hex.pm/packages/midgard_packer) | Builds and inspects shipments for Mix, rebar3, and Gleam projects |
| [`midgard_erlang`](https://hex.pm/packages/midgard_erlang) | The Erlang SDK: `midgard:serve/2` and the request and response records |
| [`midgard_gleam`](https://hex.pm/packages/midgard_gleam) | The Gleam SDK: `midgard.serve` and the `Request` and `Response` types |
| [`rebar3_midgard`](https://hex.pm/packages/rebar3_midgard) | `rebar3 midgard pack`, `inspect`, and `deploy` |

## License

Midgard is licensed under the [MIT License](LICENSE).
