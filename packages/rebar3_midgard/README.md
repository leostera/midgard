# rebar3_midgard

Serve and deploy Erlang workers from rebar3.

Declare the SDK and the plugin in `rebar.config`, and name the entry module:

```erlang
{deps, [{midgard, "0.6.0", {pkg, midgard_erlang}}]}.
{project_plugins, [{rebar3_midgard, "0.6.0"}]}.
{midgard, [{version, "0.6"}, {entry, my_worker}]}.
```

Then:

```sh
rebar3 eunit
rebar3 midgard dev      # serves it on http://127.0.0.1:8080 and reloads it on every save
rebar3 midgard deploy   # puts it online and prints its URL
```

> Midgard is a tech demo. It requires OTP 29.

## Commands

| Command | Does |
| --- | --- |
| `rebar3 midgard dev` | Serves the worker and reloads it every time you save |
| `rebar3 midgard pack` | Compiles and packs the worker into `APP.midgard/`, checked in libbeam |
| `rebar3 midgard deploy` | Builds, checks and deploys the worker, and prints its URL |
| `rebar3 midgard login`, `rebar3 midgard logout` | Signs this machine in to the hosted platform, and out |
| `rebar3 midgard install` | Downloads the binary ahead of time, as for a CI image |

`{midgard, [...]}` takes `version`, the binary's MAJOR.MINOR (the plugin's own by default), `entry`, `function` (`handle` by default) and `protocol` (`"midgard.bytes.v1"` by default).

Every command runs that `midgard` binary, which the first command to need it downloads from the GitHub release, checks against the release's `SHA256SUMS` and caches. No Elixir is needed. Arguments after `--` go to the binary, as in `rebar3 midgard dev -- --listen 127.0.0.1:4000`; `rebar3 midgard dev -- --help` lists them. `MIDGARD_BIN` names a binary to run instead.

See the [Erlang example](https://github.com/leostera/midgard/tree/main/examples/erlang_worker) for a complete worker.
