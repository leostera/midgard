# RFD0008 - One repository

- Feature Name: `one-repository`
- Status: Accepted
- Author: Leandro Ostera
- Start Date: 2026-11-29
- Updated: 2026-11-29

## Summary

Move libbeam into this repository with all of its history, merged at the root so that its files keep their paths, its Bazel labels keep working and every one of its commits keeps its hash. One CI then builds and tests the engine, the runtime and the tooling together, and one release produces every artifact at one version: libbeam's C and C++ bundle, the `midgard` binary, and later the Cargo crates and Hex packages.

## Motivation

libbeam and midgard are one product in two repositories, and the split costs something every time the engine changes.

- **An engine fix takes two merges.** Supporting Elixir `main` needed a libbeam fix (funs nested in literals). It went through a libbeam branch, a manual run on three machines, a merge, a bump of `runtime/LIBBEAM_REVISION`, a rebuild of the dist, and a second merge here. The fix, the runtime change that depends on it and the test that proves both belong in one commit.
- **libbeam has no CI.** Every run of its 512 tests on macOS, Linux and Windows has been done by hand.
- **midgard's CI builds libbeam anyway.** The nightly Elixir job clones libbeam at the pinned revision and builds it before it can test anything.
- **The pin drifts.** A rebase on the libbeam side once orphaned the commit the runtime had been validated against, and the runtime had to be pinned again.
- **Publishing needs one version.** A release should produce a `midgard` binary, libbeam bundles, crates and packages that are known to work together. With two repositories that is a release train; with one it is a tag.
- **The reason for the split is gone.** libbeam was kept apart partly because Harmony uses it too, but Harmony already depends on this repository for `libbeam_elixir`.

## Goals

- Every commit of libbeam's history, including its branches, is in this repository with its original hash.
- A change to the engine and the runtime change that needs it land in one commit, tested together.
- libbeam gets CI: its test suite on Linux and macOS for every change to it.
- One release workflow builds libbeam's bundle and the `midgard` binary for each supported platform.
- No engine revision is pinned inside the repository.

## Non-goals

- Publishing to crates.io or Hex. That is a separate decision; distribution and tooling are RFD0009.
- Changing libbeam's design, API or test suite.
- Moving the hosted platform off its current runtime image.
- One build system for everything. libbeam keeps Bazel, the runtime Cargo, the Elixir apps Mix.

## Guide-level explanation

The repository root is libbeam's Bazel workspace, and everything else sits beside it:

```text
MODULE.bazel, .bazelrc, BUILD.bazel   Bazel workspace (libbeam)
bazel/                                Bazel rules and toolchains
beam/                                 OTP sources, byte-identical to upstream
libbeam/                              the engine: core/, src/, include/, tests/, docs/rfds/
bench/                                benchmarks: libbeam's scheduler bench, midgard's container benches
runtime/                              the midgard binary (Cargo)
apps/, packages/                      SDKs and tooling (Mix, rebar3, Gleam)
examples/, docs/, deploy/, sites/     as before
```

Working on each part uses its own tool from where it lives:

```sh
bazel test //...                      # libbeam, from the root
cd runtime && scripts/libbeam.sh      # builds //libbeam:dist from this checkout
cargo test                            # the runtime, against it
cd apps/midgard && mix test           # an Elixir app
```

History reads as if libbeam had always been here. `git show 712bc723` shows the libbeam fix, `git log libbeam/core/fun.c` and `git blame` reach back to libbeam's first commit, and `git log --first-parent` shows midgard's own line with the import as one merge.

RFDs stay with their component. midgard's are in `docs/rfds/`, libbeam's in `libbeam/docs/rfds/`, and they are cited as "RFD0007" and "libbeam RFD0004".

## Reference-level explanation

### Architecture and boundaries

The import is a merge whose second parent is libbeam's `main`, unmodified: no `filter-repo`, no squash, no prefix. libbeam already keeps its engine under `libbeam/`, so merging at the root leaves every path, label and runfile location as it was.

One commit on libbeam's side, just before the merge, makes room:

- `README.md` moves to `libbeam/README.md` and `docs/rfds/` to `libbeam/docs/rfds/`, with their links fixed.
- The OTP dotfiles that libbeam's first commit left at its root (`.dir-locals.el`, `.editorconfig`, `.elp.toml`, `.formatter.exs`, `.gitpod.yml`, `.mailmap`), byte-identical copies of the ones in `beam/`, are removed, along with an `erl_crash.dump` committed by accident.
- `libbeam/LICENSE` records libbeam's license, Apache-2.0, which it shares with OTP.

The merge itself only combines the two `.gitignore` files. Commits after it wire the build: a `.bazelignore` keeps Bazel out of the Mix, Cargo and npm trees, the runtime builds libbeam from the checkout, and the documentation points at the new places.

libbeam's other branches come along as `libbeam/<branch>`, so no commit exists only in `leostera/libbeam`. That repository is then archived, read-only, with a pointer here.

### Data model and interfaces

- `runtime/LIBBEAM_REVISION` is deleted. `runtime/scripts/libbeam.sh` builds `//libbeam:dist` from the repository it sits in and copies it to `runtime/.libbeam/dist`, whose `REVISION` records the commit, with `-dirty` when libbeam's inputs have uncommitted changes. `LIBBEAM_DIST` still points Cargo elsewhere.
- `.gitattributes` keeps libbeam's rule, LF everywhere including Windows, now for the whole repository.
- Licenses: `libbeam/` and `beam/` are Apache-2.0; everything else stays MIT under the root `LICENSE`.
- Versions: a release tag `vX.Y.Z` versions the binary, the bundles and, once they are published, the crates and packages. libbeam's C API keeps its own ABI version, `LIBBEAM_C_API_VERSION`.

### Lifecycle and failure semantics

CI is three workflows, each run only when its inputs change:

- **libbeam**: `bazel test //...` on Linux and macOS, with Bazel's disk and repository caches, for changes to `libbeam/`, `bazel/`, `beam/`, the root Bazel files or libbeam's benchmark.
- **runtime**: builds the dist, then `cargo test` and `cargo clippy -D warnings` on Linux and macOS, for changes to `runtime/` or to libbeam's inputs.
- **Elixir main**: the nightly job from RFD0007, now caching the dist by the tree hash of libbeam's inputs instead of by a pinned revision.

The release workflow builds, for each target, `//libbeam:dist` in release mode and the `midgard` binary, and archives each as `<name>-<version>-<target>`. On a tag it attaches them to a GitHub release; on a change to the workflow it only builds, so it can be tested without publishing. Targets are Linux x86_64 and arm64 and macOS arm64 for both, and Windows x86_64 for libbeam. The runtime needs its Unix socket and signal handling made portable before it builds on Windows.

### Invariants

- Every commit of `leostera/libbeam` is reachable from this repository's `main` or a `libbeam/*` branch, with the same hash.
- The import changes no libbeam path, Bazel label or test.
- `beam/` stays byte-identical to its upstream OTP commit, erlang/otp `f38c774b` (2026-10-12): that commit's root tree hash is `beam/`'s tree hash.
- A runtime build links the libbeam of the same commit, never a pinned other one.

### Compatibility and migration

- `deploy/runtime/build-image.sh` and its workflow build the hosted platform's image from libbeam `5a8c663b`. That commit is now in this repository too; until they move, they keep fetching it from the archived repository, which stays readable.
- Harmony's sparse Git dependency on `apps/libbeam_elixir` is unaffected.
- A clone grows: the packed history from under 1 MB to about 70 MB, almost all of it OTP snapshots, and a checkout by `beam/`'s 240 MB until step 6. CI checks out shallowly.
- Open pull requests against `leostera/libbeam`: none.

### Security, privacy, and observability

Nothing changes at runtime. The release workflow publishes binaries only from tags, with `contents: write` only in the job that creates the release.

### Rollout and validation

1. This RFD.
2. The import and the build wiring. Validated by `bazel test //...` at the root, the runtime's tests against the in-tree dist, and a check that every libbeam ref resolves here with its hash.
3. CI. Validated by the workflows passing on the branch.
4. The release workflow. Validated by a run that builds every target without publishing.
5. Merge, push libbeam's branches as `libbeam/*`, archive `leostera/libbeam`.
6. Fetch OTP instead of vendoring it: a Bazel `http_archive` of erlang/otp at `f38c774b`, pinned by sha256, replaces `beam/` in the tree (it stays in history). Byte-identity is then enforced by the hash instead of by review, and checkouts shrink by 240 MB. Every label and runfile path that refers to `beam/` changes, so this step gets libbeam's full validation on macOS, Linux and Windows of its own.

Rollback before step 5 is not merging. After it, `leostera/libbeam` can be unarchived; nothing in it was rewritten.

## Drawbacks

- Clones are bigger, and most of the size is OTP sources that only libbeam needs.
- A mostly Mix repository gets Bazel at its root. People working on the Elixir apps never need it, but they see it.
- CI minutes: libbeam's suite is the slowest part of every run that touches the engine.
- Two licenses in one repository need to stay clearly separated.

## Rationale and alternatives

### Proposed design

Merging at the root is the only option that keeps every hash and every path: hashes because the commits are libbeam's own, paths because libbeam already keeps its engine in `libbeam/`. Every hash quoted in RFDs, benchmark file names and commit messages keeps working, and so does `git blame`.

### Simpler or narrower approach

Keep two repositories and give libbeam its own CI and releases. That solves the missing CI but keeps two merges per engine fix, the pin, and a release train between two version numbers.

### Other alternatives considered

- **`git filter-repo` into a subdirectory:** clean paths, but every libbeam commit gets a new hash, and every hash already quoted needs a map to the archived repository.
- **`git subtree add --prefix=libbeam`:** keeps the hashes, but the engine would live at `libbeam/libbeam/`, every label would change, and blame stops at the merge.
- **A Git submodule:** keeps two repositories and turns the pin into a submodule pointer.

### Do nothing

Every engine change keeps costing two merges and a hand-run test matrix, and releases need coordinating across repositories.

## Prior art

- **Wasmtime and Cranelift.** Cranelift moved into the Wasmtime repository and its crates are still published from there: the engine and its main user share CI and releases.
- **workerd and V8.** workerd keeps V8 outside and pulls it in with Bazel, because V8 is Google's and moves on its own schedule. libbeam is ours.
- **rusty_v8.** Its crate downloads a prebuilt V8 static library for its version from GitHub releases, which is how a `libbeam-sys` crate can avoid building libbeam with Bazel (RFD0009).

## Unresolved questions

### Before acceptance

- None.

### During implementation

- Whether GitHub's Windows runners have a toolchain close enough to the one libbeam is tested with (clang-cl 22, Strawberry Perl, Git bash) to run its suite in CI.
- How large Bazel's caches can grow before restoring them costs more than rebuilding.

### Out of scope

- Distribution and tooling: crates, Hex packages and the Mix tasks that download the binary (RFD0009).
- Moving the hosted platform to the binary.

## Future possibilities

With the engine, the runtime and the SDKs in one tree, one change can add a libbeam capability, expose it in the runtime and use it from the SDKs, tested end to end in one CI run.
