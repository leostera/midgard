# RFD0010 - One binary and its front doors

- Feature Name: `midgard-distribution`
- Status: Accepted
- Author: Leandro Ostera
- Start Date: 2026-11-30
- Updated: 2026-11-30

## Summary

The `midgard` binary becomes the one tool that builds, packs, serves and deploys workers in every BEAM language. Each ecosystem reaches it through the front door it already knows. Elixir developers run `mix archive.install hex midgard_cli`, then `mix midgard.new`, `mix midgard.dev` and `mix midgard.deploy`; the archive scaffolds projects itself, and for everything else downloads the binary the project pins in `midgard.exs` and runs it. rebar3 developers get the same through the `rebar3_midgard` plugin. Gleam developers, and anyone else, install the binary itself with Homebrew, a release archive or Cargo. Hex keeps the three SDKs and the two front doors; `midgard_packer` is retired. Everything ships at one MAJOR.MINOR version from one release.

## Motivation

Midgard has two sets of tools that do the same work, and each user needs the wrong one:

- **Erlang and Gleam developers need Elixir to deploy.** `rebar3_midgard` shells out to `mix packer.pack`, `mix packer.inspect` and `mix midgard.deploy`, and the Gleam quickstart runs `mix packer.pack`. The binary packs both without Elixir (RFD0007), but nothing they use calls it.
- **Elixir developers need a pinned Elixir.** Packer refuses any Elixir but revision `13299af`, so the quickstart starts by building Elixir from source. The binary works with any recent Elixir `main`.
- **Every step has two implementations.** Packer packs and shakes in Elixir, and `midgard pack` does it in Rust. `mix midgard.deploy` uploads in Elixir, and the binary will need its own deploy client for the platform it serves (RFD0006 stage 3).
- **The binary alone would be foreign to Elixir developers.** They expect `mix archive.install hex phx_new` and `mix phx.new`, not Homebrew. Telling them to install a Rust binary first would be a worse start than today's.
- **Versions disagree.** The Hex packages are at 0.4.0 and the binary at 0.5.0, released by different processes.

## Goals

- One `mix archive.install hex midgard_cli` gives an Elixir developer everything: scaffolding, the binary, the dev loop and deploys. No Homebrew, no Rust, no pinned Elixir.
- Erlang and Gleam developers never need Elixir.
- One implementation of each step, in the binary. The front doors find the binary and translate configuration; they don't build, pack or deploy.
- A project pins the binary's version, so a team and its CI run the same `midgard`.
- One version everywhere, MAJOR.MINOR, released by one tag.

## Non-goals

- Changing the artifact format, the SDKs' APIs or `midgard.json`'s meaning.
- Moving the hosted platform onto the binary. That is RFD0006 stage 3; this RFD deploys to the platform as it is.
- Accounts beyond what RFD0004 already describes.
- Package managers beyond Homebrew: homebrew-core, Scoop, winget, apt.
- A Gleam front door. Gleam has no plugins; Gleam developers run the binary.

## Guide-level explanation

### Elixir

```console
$ mix archive.install hex midgard_cli
$ mix midgard.new hello_worker
* creating hello_worker/mix.exs
* creating hello_worker/midgard.exs
...
$ cd hello_worker && mix deps.get && mix test
$ mix midgard.dev
✓ midgard 0.6.0 (aarch64-apple-darwin) 1.9 MB 0.8s
serving hello_worker on http://127.0.0.1:8080
$ mix midgard.deploy
```

Mix archives can't run code when they're installed, so the binary arrives the first time a task needs it, here `mix midgard.dev`. `mix midgard.new` writes the project from templates in the archive and needs no binary. `mix midgard.install` fetches it ahead of time, for CI images.

The project describes itself in `midgard.exs`, which reads like `mix.exs`:

```elixir
defmodule HelloWorker.Midgard do
  use Midgard.Project

  def project do
    [
      midgard: "0.6",
      workers: [hello_worker: [entry: HelloWorker, limits: [memory_mib: 256]]]
    ]
  end
end
```

`midgard: "0.6"` pins the binary. Releases are MAJOR.MINOR, so the pin names exactly one binary, `0.6.0`. Everyone who runs `mix midgard.dev` in this project gets it, whatever archive version they installed. `midgard.exs` replaces `midgard.config.exs` and Packer's `packer:` key in `mix.exs`.

### Erlang

```console
$ rebar3 new lib hello_worker && cd hello_worker
$ # rebar.config: {project_plugins, [rebar3_midgard]} and {midgard, [{version, "0.6"}, {entry, hello_worker}]}
$ rebar3 midgard dev
$ rebar3 midgard deploy
```

The plugin is a project plugin, fetched from Hex by rebar3 itself. It reads the same pin from `rebar.config`, downloads the same binary into the same cache, and runs it. No Elixir is involved.

### Gleam, and everyone else

```console
$ brew tap leostera/midgard https://github.com/leostera/midgard
$ brew install leostera/midgard/midgard
$ gleam new hello_worker && cd hello_worker && gleam add midgard_gleam
$ midgard dev
$ midgard deploy
```

The binary is also an archive on every GitHub release and, once the name is ours, `cargo install midgard`.

## Reference-level explanation

### What ships where

| Channel | What | Built by |
| --- | --- | --- |
| GitHub releases | `midgard` for five targets, libbeam's C and C++ bundle, `SHA256SUMS` | the release workflow |
| Homebrew | `Formula/midgard.rb`, pointing at the release archives | the release workflow |
| crates.io | `libbeam-sys`, `libbeam`, and `midgard` once its name is ours | the release workflow, by trusted publishing |
| Hex | SDKs: `midgard`, `midgard_erlang`, `midgard_gleam` | `scripts/release.sh publish` |
| Hex | Front doors: `midgard_cli` (Mix archive), `rebar3_midgard` (rebar3 plugin) | `scripts/release.sh publish` |
| Hex | `midgard_packer`: retired, no new versions | |

### The binary

The binary gains three commands, next to `serve`, `check`, `pack` and `dev`:

- `midgard login` and `midgard logout` own the credentials, at the path `midgard_cli` uses today (`credentials.json` in the user configuration directory, mode 0600), so existing sign-ins keep working.
- `midgard deploy [DIR]` builds and packs like `midgard dev`, then uploads to the hosted platform through its current API, as `mix midgard.deploy` does: it waits for `GET /api/deployments/ready`, then sends the shipment to `POST /api/deployments/:app`. When the platform runs the binary (RFD0006 stage 3), the same command speaks the control API and uploads only the modules the platform lacks.

### The front doors

`mix midgard.new` stays in Elixir, in the archive: its templates write `mix.exs` with the SDK at the archive's own MAJOR.MINOR (`{:midgard, "~> 0.6"}`), and `midgard.exs` with the same pin (`midgard: "0.6"`), so the one-version rule keeps them in step. Erlang and Gleam projects start with `rebar3 new` and `gleam new`, as today.

Otherwise, `midgard_cli` and `rebar3_midgard` do three things, and nothing else:

1. **Find the binary.** `MIDGARD_BIN`, when set, wins. Otherwise the pinned version (from `midgard.exs` or `rebar.config`, or the front door's own version when there's no pin) is looked up in the cache, `midgard/bin/VERSION/` under the user cache directory (`:filename.basedir(:user_cache, "midgard")`). The `PATH` isn't consulted, so a Homebrew binary of another version is never picked by accident.
2. **Download it when it's missing.** The target comes from `:os.type()` and `:erlang.system_info(:system_architecture)`: `aarch64-apple-darwin`, `x86_64-apple-darwin`, `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu` or `x86_64-pc-windows-msvc`. The archive and `SHA256SUMS` come from `https://github.com/leostera/midgard/releases/download/vVERSION/`; the archive must match its checksum. It is unpacked into a temporary directory and renamed into place, so two tasks downloading at once leave one good copy. Progress is one line: `✓ midgard 0.6.0 (aarch64-apple-darwin) 1.9 MB 0.8s`.
3. **Run it.** `mix midgard.dev ARGS` runs `midgard dev ARGS` in the project directory and exits with its status. The binary's stderr is the front door's own, so logs reach the terminal with their colors; its stdout is copied through; its stdin is a pipe from the front door, which closes however the front door exits, and `dev` gets `--exit-on-stdin-close` so it never outlives it. The one translation is configuration: `midgard_cli` evaluates `midgard.exs` (`Midgard.Project` is defined in the archive, not in the SDK, so it never ships inside a worker), checks it, and hands the binary flags: `--app`, `--entry`, `--function` and `--protocol` from the worker, `--env` from Mix or the rebar3 profile, and `--otp-root` and `--elixir-root` from the VM the front door runs on, so the binary packs against the toolchain that built the project. A flag given on the command line wins.

The download is one Erlang module, `midgard_bin`, written once in `packages/rebar3_midgard/src/` and compiled into both front doors, so Mix and rebar3 can't drift apart. Hex packages can't hold symlinks, so `midgard_cli` carries a copy, and its tests fail when the copy differs.

| Task | Runs |
| --- | --- |
| `mix midgard.new NAME` | nothing: the archive writes the project |
| `mix midgard.install` | only the download |
| `mix midgard.dev` | `midgard dev` |
| `mix midgard.build` | `mix compile`, then `midgard pack` |
| `mix midgard.deploy` | `midgard deploy` |
| `mix midgard.login`, `mix midgard.logout` | `midgard login`, `midgard logout` |

`rebar3 midgard dev`, `pack`, `deploy`, `login` and `logout` map the same way.

### Releases

One tag releases everything, `vMAJOR.MINOR.0`; there are no patch versions (RELEASING.md). Today `scripts/release.sh publish` sends the six Hex packages from a laptop and `scripts/release.sh tag` starts the workflow for the rest. This RFD moves Hex publishing into the release workflow too, after the GitHub release, so a release can't ship front doors whose binary doesn't exist yet. Hex has no trusted publishing, so the workflow reads a Hex API key with permission to publish, `HEX_API_KEY`, a secret of the `release` environment that only the publishing jobs can read.

### Invariants

- Every front-door task runs exactly one binary, of exactly one version, and says which when it downloads one.
- A downloaded binary is used only after its archive matched the release's `SHA256SUMS`.
- Apart from `mix midgard.new`'s templates, the front doors contain no build, packing or deploy logic; a bug fixed in the binary is fixed for every language.
- A project's `midgard.exs` or `rebar.config` pin decides the binary, not the version of the front door installed.
- The SDKs never depend on the front doors, so nothing from them ships inside a worker.

### Compatibility and migration

- This replaces RFD0007's "From Mix": the tasks find the binary as above, never on the `PATH`, and its phase 4 deletes `apps/packer` as step 6 below.
- `midgard.config.exs` and the `packer:` key go in one cut: `mix midgard.new` writes `midgard.exs`, and the examples move to it. A project with `midgard.config.exs` gets an error naming the file to write instead.
- `midgard_cli` 0.4.0 keeps working against the hosted platform until the new archive is out.
- Elixir deploys to the hosted platform without the pinned Elixir need the platform's runtime image rebuilt on the current libbeam, as RFD0007 notes; until then, `mix midgard.deploy` keeps refusing other Elixir builds.
- `midgard_packer` is retired on Hex (`mix hex.retire midgard_packer 0.4.0 deprecated`) with a message pointing to `midgard_cli`, as soon as both front doors run the binary. Elixir workers then deploy unshaken until the binary shakes (RFD0007 phase 3): an unshaken `hello_worker` packs to 7.5 MB, under the platform's 24 MB upload limit, and its 443 modules take about 4 s to load.

### Security, privacy, and observability

The front doors download and run code, so the trust root is the GitHub release, as it is for the Homebrew formula: the checksum proves the archive is the one the release published, not that the release is good. Downloads use HTTPS with OTP's system certificates (`public_key:cacerts_get/0`). Credentials move from Elixir to the binary without changing where they live or their mode. Nothing new is logged.

### Rollout and validation

1. **Binary:** `login`, `logout` and `deploy`, tested against a local platform (`apps/midgard_platform`) the way `mix midgard.deploy` is today.
2. **`midgard_cli`:** `Midgard.Project` and `midgard.exs`, the download, and the tasks above. Tested by installing the built archive in a fresh `MIX_HOME`, creating a project and serving it, on macOS, Linux and Windows.
3. **`rebar3_midgard`:** the same, against the Erlang example.
4. **Release:** Hex publishing moves into the release workflow.
5. **Docs:** the README quickstarts switch to the front doors; `scripts/smoke-test-quickstarts.sh` follows them from Hex.
6. **Retire** `midgard_packer` and delete `apps/packer` (RFD0007 phase 4), without waiting for shaking in the binary.

## Drawbacks

- **The first run needs the network.** An offline machine without a cached binary can't run any task. `MIDGARD_BIN` is the way out.
- **Five targets.** Alpine and other musl systems, FreeBSD and Windows on Arm get no download; they build with Cargo and set `MIDGARD_BIN`. Alpine matters, because Elixir CI images often use it.
- **Three places know the archive names:** the release workflow, the formula generator and the front doors' download. A rename has to change all three.
- **A global archive and a per-project pin can disagree.** That's intended, but `mix midgard.dev` running 0.6 under an 0.7 archive may surprise someone; the download line names the version.

## Rationale and alternatives

### Proposed design

The work lives once, in the binary. The front doors give each ecosystem its usual first commands, and they cost little because they only find, fetch and run.

### Only the binary

Ship Homebrew, archives and Cargo, and retire every Hex tool. It is the least code, but Elixir developers would start with a Rust binary instead of `mix archive.install`, and rebar3 developers would lose `rebar3 midgard`. Rejected: Midgard should feel native in each ecosystem.

### A generator archive and a dev dependency, as Phoenix does

`midgard_new` would only scaffold, like `phx_new`, and a dev-only dependency would provide the tasks and the binary, like `esbuild`. It keeps the global archive tiny, and the dependency pins the binary. Rejected because one archive is simpler to explain ("install `midgard_cli`"), the name already exists, and `midgard.exs` gives the same per-project pin without a dependency.

### Put the binaries inside the Hex packages

No download, so no first-run network access. But every install would carry five binaries of about 2 MB each, and Mix archives are built per Elixir version, not per platform. Rejected.

### Scaffold in the binary

`midgard new --elixir | --erlang | --gleam` would be one generator for three languages. Rejected: `mix midgard.new` already exists and works in Elixir, and `rebar3 new` and `gleam new` already start Erlang and Gleam projects. A Gleam project then needs `gleam add midgard_gleam`, and a rebar3 project the SDK, the plugin and the pin in `rebar.config`.

### Keep Packer and the Elixir tools

Every step keeps two implementations, Erlang and Gleam keep needing Elixir, and Elixir keeps its pin.

### Do nothing

The Hex tools and the binary drift further apart with each feature, and the binary's dev loop stays out of reach for Erlang and Gleam developers.

## Prior art

- **Phoenix:** `phx_new` is a global archive with one task, and `phoenix` brings the project's tasks. The lesson taken: the first command is a Mix command. The lesson left: two packages to explain.
- **`esbuild` and `tailwind` on Hex:** download a pinned binary per platform on first use, with the version in the project's configuration. The front doors download the same way.
- **Gleam:** one binary from GitHub releases and Homebrew, with no Hex front door. Gleam developers already work this way.
- **git-twig:** release archives, a Homebrew formula generated from them in the release workflow, and an npm package. Midgard's release workflow follows it.

## Unresolved questions

### Decided before acceptance

- `mix midgard.new` stays in Elixir, in `midgard_cli`; the binary gets no `new` command.
- `midgard_packer` is retired before the binary shakes, and Elixir workers deploy unshaken until it does.
- A Hex API key, as a secret of the `release` environment, publishes from CI.

### During implementation

- ~~How `midgard_cli` writes `midgard.json` for a pinned binary older than itself.~~ It writes none: the front doors pass flags, which `dev`, `pack` and `deploy` have taken since the binary gained `deploy`.
- ~~Whether the cache keeps every version or prunes old ones.~~ It keeps every version, a few megabytes each; pruning can come with `midgard upgrade`.
- A musl build for Alpine.

### Out of scope

- The hosted platform on the binary (RFD0006 stage 3).
- homebrew-core, Scoop, winget.

## Future possibilities

- A `leostera/homebrew-midgard` tap, so `brew install leostera/midgard/midgard` works without `brew tap URL` first, and the tap stops cloning this repository.
- `midgard upgrade`, which moves a project's pin and migrates its configuration across versions.
- An npm package carrying every binary, as git-twig has, for JavaScript tooling.
- `midgard new` for Erlang and Gleam, if starting from `rebar3 new` and `gleam new` proves to be a stumbling block.
