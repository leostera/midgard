# Releasing

A release ships everything at one version: the six Hex packages (`midgard`, `midgard_packer`, `midgard_cli`, `midgard_erlang`, `rebar3_midgard`, and `midgard_gleam`), the `midgard` binary, libbeam's C and C++ bundle, and the `libbeam-sys` and `libbeam` crates. Never release a subset; the scaffold, SDKs, plugin, examples, and docs pin each other's versions.

Versions are MAJOR.MINOR. Hex and crates.io need three numbers, so the patch is always 0: 0.5.0, then 0.6.0. We don't release patch versions; a fix ships in the next minor. The script and the release workflow both refuse a patch version.

`scripts/release.sh` runs the whole process. Each step refuses to run if an earlier one hasn't completed.

## Prerequisites

- Elixir, OTP 29, Rebar3 with the `rebar3_hex` plugin, Gleam, Bun, and Rust.
- Hex credentials for each tool: `mix hex.user auth` and `rebar3 hex user auth`. `gleam publish` asks for its own credentials, or reads `HEXPM_API_KEY`.
- If Mix reports `Unknown CA` or `token_refresh_unavailable`, export `HEX_CACERTS_PATH=/etc/ssl/cert.pem`. The script sets this by default.

## Release

```sh
scripts/release.sh bump 0.6        # 1. set the version everywhere
git diff                           #    review, then commit and push
scripts/release.sh check           # 2. every test suite + build all six tarballs
scripts/release.sh publish --dry-run
scripts/release.sh publish         # 3. publish all six to Hex
scripts/release.sh tag             # 4. tag it: CI releases the binary and crates
scripts/release.sh finalize        # 5. point examples at Hex, commit, push
scripts/release.sh smoke           # 6. run the website quickstarts against Hex
scripts/release.sh deploy-site     # 7. deploy and verify midgard.leostera.dev
```

After `bump` and a commit, `scripts/release.sh all` runs steps 2–7 in order.

### 1. `bump MAJOR.MINOR`

Rewrites the version in every package manifest, in the Cargo workspace and `Cargo.lock`, in the scaffold's `~> MAJOR.MINOR` requirements, and in the tests, docs, website, and example configs that pin it. It then points the Gleam example at the local SDK so unreleased SDK changes are tested before publishing, and lists any remaining mentions of the old version for you to review.

### 2. `check`

Runs the Elixir umbrella tests, the Erlang SDK and example EUnit suites, the Rebar3 plugin compile, the Gleam builds and format checks, and the website tests, typecheck, and build. Then it builds all six Hex tarballs without publishing them, and confirms each declares the release version and ships its README.

### 3. `publish [--dry-run]`

Requires a clean, pushed working tree, the same version in all six packages, and Hex sign-ins for Mix and Rebar3. It publishes the SDKs before the tools that scaffold projects depending on them, then waits until Hex lists all six. Packages already published at this version are skipped, so after a failure you can fix the problem and rerun it. `--dry-run` runs the pre-flight checks and prints what would be published.

Packages are published without HexDocs, as in earlier releases; the READMEs link to GitHub.

### 4. `tag`

Requires a clean, pushed working tree. Pushes the version's tag, `vMAJOR.MINOR.0`, which starts the release workflow for [the binary and the Rust crates](#the-midgard-binary-and-the-rust-crates). A tag that already exists is left alone.

### 5. `finalize`

Points the Gleam example at the published `midgard_gleam`, relocks the Erlang example against Hex (its `_checkouts` development symlinks are moved aside while Rebar3 writes the lock, then restored), reruns the Packer tests, and commits and pushes the result.

### 6. `smoke [elixir] [gleam] [erlang]`

Runs `scripts/smoke-test-quickstarts.sh`. It follows the website quickstarts in throwaway directories with a fresh `MIX_HOME`, installs everything from Hex, deploys each worker to the public demo, and checks that `GET /` returns `Hello Joe!`. The Elixir quickstart uses the pinned Elixir from `/tmp/midgard-toolchain` (or `MIDGARD_ELIXIR_TOOLCHAIN`), and builds it if it's missing.

### 7. `deploy-site`

The website shows the new install commands, so this refuses to run until all six packages are live. It deploys the site and checks that the live bundle shows the new version.

## The `midgard` binary and the Rust crates

The tag that `scripts/release.sh tag` pushes starts [the release workflow](.github/workflows/release.yml). It:

1. Refuses a tag that doesn't name the workspace's version, or names a patch version.
2. Builds `midgard` and libbeam's bundle for macOS (arm64 and x86_64, macOS 11 and later), Linux (x86_64 and arm64, glibc 2.35 and later) and Windows (x86_64), and checks that each binary runs.
3. Builds each crate from its package, as crates.io users will.
4. Publishes the GitHub release, with the archives and `SHA256SUMS`.
5. Commits `Formula/midgard.rb`, pointing at the new archives, to `main`.
6. Publishes the crates that aren't on crates.io yet.

If a step fails, fix the cause and rerun the workflow: it replaces the release's archives and skips crates already published. A push that changes the workflow runs steps 1–3, so it can be tested.

### crates.io

The workflow signs in to crates.io with trusted publishing, so the repository holds no crates.io token. A crate's first version can't be published that way. Publish it by hand (`cargo publish -p libbeam-sys`, then `cargo publish -p libbeam`). Then, in each crate's settings on crates.io, add a trusted publisher: repository `leostera/midgard`, workflow `release.yml`, environment `release`.

The `midgard` crate isn't published, because its name on crates.io belongs to another project. Until it's ours, `cargo install --locked --git https://github.com/leostera/midgard midgard` builds it.
