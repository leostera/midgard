# RFD0007 - Packing in the midgard binary

- Feature Name: `midgard-pack`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-11-29
- Updated: 2026-11-29

## Summary

Move Packer from Elixir into the `midgard` binary as `midgard pack`, and add `midgard dev`. The project's build tool still compiles (`mix compile`, `rebar3 compile`, `gleam export erlang-shipment`). `midgard pack` reads what it produced, the `.app` files and BEAM files, and resolves the closure into Elixir and OTP. It then shakes it, writes the artifact, and proves the artifact by loading it into libbeam and probing it, as `midgard check` does. `midgard dev` builds, packs and serves a project, and redeploys it by content hash whenever it changes. The `mix midgard.*` tasks become thin wrappers, and `apps/packer` is deleted once the Rust packer matches it.

## Motivation

RFD0006 put serving in one Rust binary and left building in Elixir. Packing is the part of building that isn't compiling, and keeping it in Elixir costs more than it looks:

- **Gleam and Erlang developers need Elixir to ship.** `mix packer.pack --project DIR --gleam` runs inside Midgard's Mix umbrella. A Gleam developer has `gleam` and `erl`. They shouldn't also need another language's toolchain and a checkout of this repository.
- **The artifact format has two implementations.** Packer writes and verifies it in Elixir (`Packer.Artifact`, `Packer.Verifier`); the runtime reads and verifies it in Rust (`manifest.rs`, `artifact.rs`). Every format change is two changes, and the two can disagree.
- **Packer guesses what libbeam accepts.** `Packer.Profile` checks imports and opcodes against a snapshot of an old libbeam (`libbeam:5a8c663b`). The binary links libbeam: it can load the artifact and know.
- **The dev loop spans two programs.** Mix packs and the binary serves. The content-hash deploy client (manifest, missing modules, retry) would have to be written again in Elixir, and once more for Gleam.
- **Shaking depends on the Erlang compiler.** `Packer.Shake` rebuilds every kept module from its Core Erlang or abstract code with the module's own compile options. That needs debug info in every module, a compiler that matches the one that built them, and a per-user cache to be fast.

## Goals

- `midgard pack` makes artifacts for Mix, rebar3 and Gleam projects with nothing but the binary and the project's own build tool. Erlang and Gleam projects need no Elixir.
- One implementation of the artifact format, shared by `pack`, `check` and `serve`.
- Every artifact `midgard pack` writes has loaded in libbeam, and its entrypoint has answered.
- Shaking for every BEAM language, from bytecode, without debug info or the Erlang compiler.
- `midgard dev`: save a file, send a request, and the new version answers it within seconds, without restarting anything.
- Reproducible output: the same inputs give the same bytes.

## Non-goals

- Compiling. Mix, rebar3 and Gleam stay in charge of builds, dependencies and protocol consolidation.
- Evaluating `mix.exs` or `midgard.exs`. They are Elixir; the Mix tasks turn them into flags and `midgard.json`.
- Deploying to the platform (`mix midgard.deploy` with an account). That moves when the platform runs the binary (RFD0006 stage 3).
- Changing the artifact format.
- Hot code loading. A new version is still a new Isolate.

## Guide-level explanation

### Packing

```console
$ mix compile
$ midgard pack --entry HelloWorker
packed hello_worker.midgard: 210 modules, 1.6 MB, shaken
checked: loaded in 0.9 s, HelloWorker.__midgard_call__/1 answered
```

`midgard pack [DIR]` works out what kind of project `DIR` (default `.`) is and reads its compiled output:

| Project | Found by | Reads |
| --- | --- | --- |
| Mix | `mix.exs` | `_build/$MIX_ENV/lib/*/ebin`, with `_build/$MIX_ENV/lib/<app>/consolidated` taking precedence over every other copy of a protocol |
| rebar3 | `rebar.config` | `_build/default/lib/*/ebin` |
| Gleam | `gleam.toml` | `build/erlang-shipment/*/ebin` |
| anything else | `--lib DIR` (repeatable) | `DIR/*/ebin` |

Elixir and OTP come from the toolchain on `PATH` (`elixir`, `erl`), or from `--elixir-root` and `--otp-root`. `--entry` names the entry module; `--function` and `--protocol` default to what the SDKs generate (`__midgard_call__` and `midgard.bytes.v1` for Elixir, `handle` for Erlang and Gleam). `--no-shake` ships the whole closure. `--output` picks the directory (`<app>.midgard`).

### The dev loop

```console
$ midgard dev
serving hello_worker on http://127.0.0.1:8080
watching /src/hello_worker
built with mix compile in 0.7 s
packed 443 modules, 7.4 MB in 0.2 s; 443 changed
deployed 71195ea02284 (loaded in 3.9 s)
changed lib/hello_worker/greeter.ex
built with mix compile in 0.6 s
packed 443 modules, 7.4 MB in 0.2 s; 1 changed
redeployed 71195ea02284 -> d065c0744be7 (loaded in 3.9 s)
```

`midgard dev` runs the project's build command, packs in memory, and deploys into a runtime in the same process, through the same path the control API uses. It watches the project directory, except build output and fetched dependencies, and when a file changes it does it again. A redeploy sends nothing anywhere; it only loads a fresh Isolate. A failed build, pack, load or probe is printed and the previous version keeps serving.

### From Mix

`mix midgard.build` becomes `mix compile` followed by `midgard pack` with the entry from `midgard.exs` (or today's `packer:` key). `mix midgard.dev` runs `midgard dev`. The tasks find the binary at `MIDGARD_BIN` or on `PATH`. The `packer` dependency disappears from projects. [RFD0010](RFD0010-one-binary-and-its-front-doors.md) replaces this: the tasks download the version the project pins and never look on the `PATH`.

## Reference-level explanation

### Architecture and boundaries

Packing is a library in `crates/midgard`, beside the runtime, so `pack`, `check` and `serve` share one reader and one writer for manifests and one way to load an Isolate:

- `beam.rs` reads and writes BEAM files: the IFF container, `AtU8` (the Erlang/OTP 28 form with a negative count and compact lengths, and the older one), `ImpT`, `ExpT`, `LocT`, `FunT`, `LitT` (uncompressed since Erlang/OTP 28, zlib before), `Attr` and `CInf`, with an external term format decoder for literals and attributes.
- `app.rs` parses `.app` files, which are Erlang terms in text.
- `project.rs` detects the project and lists its library directories; `toolchain.rs` finds OTP's and Elixir's library directories and versions.
- `closure.rs` resolves applications and modules; `shake.rs` removes unreachable functions; `pack.rs` writes the artifact.
- `manifest.rs` gains a writer next to its reader.

The build tool is the only thing that runs project code at build time. `midgard pack` reads files, and loads the result into libbeam to check it.

### What ships

1. **Applications come from `.app` files**, as in `mix release`. Starting from the project's application, follow `applications` and `included_applications`, and `optional_applications` that are present. Look each one up in the project's library directories, then Elixir's, then OTP's.
2. **Project applications ship whole**: every module their `.app` lists, from their `ebin`, and nothing else in it. An application is a project application when it was found in the project's library directories. A Mix project's consolidated protocols replace the modules of the same name, and the project's application owns them, as it does today.
3. **Elixir and OTP ship what the closure reaches** from the project's modules. `Packer.RuntimeClosure` defines the closure with three rules, and they carry over unchanged: imports, external fun literals, and for a consolidated protocol (a module exporting `__protocol__/1`), the implementation modules named by atoms in its atom table. `erlang` is native in libbeam and never ships.
4. **A module the closure needs and no application provides is an error** that names the module that needs it.
5. **Chunks**: shipped modules keep `AtU8 Code StrT ImpT ExpT FunT LitT LocT Attr CInf Line Type Meta`, the set `Packer.Shake` keeps today. Debug info, docs and Elixir's type-check data go, shaken or not. In RFD0003's measurement those were 11 of the 17.9 MB of a hello world closure. A manifest's `size` and `sha256` describe the bytes that ship.
6. **Ownership**: a module belongs to the application whose `.app` lists it. Dependency records carry the `.app`'s `vsn`. Today OTP's records carry directory names like `stdlib-8.1.1`, and Elixir's carry `elixir`.

The output is reproducible: modules sorted by name, manifest keys in a fixed order, no timestamps, chunks in their original order. The directory is staged beside the destination and renamed into place.

### Shaking from bytecode

The rules are RFD0003's, read from instructions instead of abstract code. Roots are the entrypoint and the `keep` list.

- Local calls (`call`, `call_last`, `call_only`) and lambdas (`make_fun3`, through `FunT`) reach local functions.
- `call_ext*`, `bif*` and `gc_bif*` (through `ImpT`), and external fun literals, reach exports.
- `apply`, `apply_last` and `erlang:apply/3` reach `f/a` in every module named by an atom in reachable code when `f` is a constant. That is the case when a backward scan inside the block finds an atom moved into the function's register. Otherwise the call is an unknown-target site, reported as it is today.
- Atoms in reachable instructions and literals name the modules a computed call may reach. `binary_to_atom/1,2` and `list_to_atom/1` of a literal count as that atom. Spawn calls with a literal MFA reach it.

Rewriting a module removes the instruction ranges of unreachable functions and rebuilds `ExpT`, `LocT` and `FunT`. It drops imports no kept function uses, renumbers the `ImpT` and `FunT` indexes in kept instructions, and updates the function count in the code header. Atoms, literals, line records and types stay as they are, so every kept instruction is what the compiler emitted apart from those indexes. A module that the shaker can't rewrite ships whole with its roots kept, as `Packer.Shake` does with a module it can't rebuild.

### Checking

`midgard pack` ends by doing what `midgard check` does with the artifact it wrote. It reads it back with the runtime's reader, loads it into a throwaway Engine with the runtime's limits, and probes a `midgard.bytes.v1` entrypoint with the runtime's probe, `GET /`. A pack that fails the check removes its output and exits non-zero. `Packer.Verifier`'s schema checks become the runtime's reader. `Packer.Profile`'s import and opcode lists become libbeam itself.

### Lifecycle and failure semantics

- `midgard pack` either writes a checked artifact or writes nothing. Errors name the application, module and stage.
- `midgard dev` keeps the last version that loaded and answered. It prints build output, pack errors and load or probe failures, and keeps watching. Two changes in quick succession build once. A change during a build triggers one more build after it.
- `midgard dev` binds `127.0.0.1` by default, has no control listener unless asked for one, and stops like `midgard serve`.

### Invariants

- Everything that ships is listed by its owner's `.app` or reached by the closure. Nothing else in an `ebin` ships.
- Shaking only removes functions, and renumbers indexes to match.
- The same project, toolchain and flags produce the same bytes.
- Every artifact `midgard pack` reports success for has loaded in libbeam and, for `midgard.bytes.v1`, answered its probe.

### Compatibility and migration

- The artifact format doesn't change. The runtime and today's platform accept artifacts from either packer.
- **Phase 1**: `midgard pack` without shaking: the reader, the closure and the check. It is compared with `mix midgard.build --no-shake` on the examples: the same modules, owners and entrypoint, and the same bytes once both are stripped. On `hello_worker` both ship the same 443 modules, and 442 are byte-identical after stripping. The other is `Elixir.Jason.Encoder`: Packer ships jason's unconsolidated protocol, because it seeds every dependency's BEAM files before it consults the code path, while `midgard pack` ships the consolidated one, as Mix runs it. Both artifacts answer every route of the example identically. The Erlang and Gleam examples ship the same two modules each.
- **Phase 2**: `midgard dev`, which doesn't depend on shaking. On `hello_worker` a change costs about 0.6 s of `mix compile` and 0.2 s of packing, then about 4 s for libbeam to load the 443 modules of the whole closure into a fresh Isolate. Loading is the loop's cost, and shaking is what cuts it for Elixir.
- **Phase 3**: bytecode shaking, compared with `Packer.Shake` on the examples and RFD0003's stress worker. The shaken output must load in OTP (`code:load_binary/3` in a plain `erl`, whose loader rejects malformed code) and in libbeam, and answer like the unshaken worker. Kept function sets are diffed with `Packer.Shake`'s.
- **Phase 4**: the Mix tasks call the binary, then `apps/packer` and `mix packer.*` are deleted.
- **Elixir from `main`.** Packer requires Elixir 1.21.0-dev at revision `13299af` on Erlang/OTP 29 for Elixir workers. `midgard pack` requires no revision: the check at the end of every pack runs the actual artifact on the actual libbeam, which is what the pin stood in for, and its probe is a real request (RFD0006). Elixir workers build with any Elixir from `main` (`elixir: "~> 1.21-dev"` in the examples), and a nightly workflow packs, serves and calls `hello_worker` with the latest nightly Elixir, so a change in Elixir that libbeam can't run shows up the next morning. The first such change is why the pin can go: Elixir's consolidated protocols now call implementations through external funs kept inside a literal tuple, which libbeam refused until it retained funs nested in literals (libbeam `ecf60e94`). Packer keeps its pin until the hosted platform's runtime image moves to that libbeam, because the platform runs what Packer ships.

### Security, privacy, and observability

The trust model doesn't change: the build tool runs with the developer's authority, as today, and libbeam is not a security boundary, so `midgard pack` and `midgard dev` run trusted code, like `mix test`. `midgard pack` never executes project code itself except through the check, which runs the entrypoint once with an empty frame. `midgard dev` logs like `midgard serve` and adds one line per build with its duration, the modules that changed and the version that serves.

### Rollout and validation

- The BEAM reader is tested against fixtures compiled by `erlc` in the tests, in both atom-table forms and both literal-table forms, and against every module in the installed OTP.
- The `.app` parser is tested against every `.app` file in the installed OTP and Elixir.
- Packing tests build rebar3-style library directories with `erlc` and pack them. When `mix` is present, they also pack an Elixir fixture and compare the result with Packer's.
- Shaking tests load shaken modules in OTP and in libbeam and compare responses with unshaken ones.

## Drawbacks

- A bytecode rewriter must track OTP's instruction set (`genop.tab`), which grows every few releases. libbeam tracks the same set already, and the check catches what libbeam can't load. But an OTP upgrade means updating two tables, and OTP's loader, not libbeam's, is the stricter test of a rewrite.
- Mix knowledge becomes flags and conventions: the environment, the build path, where consolidated protocols live. A project with a custom `build_path` passes `--lib`.
- `mix packer.inspect`'s profile report goes away with `Packer.Profile`, until something in the binary replaces it.
- `midgard pack` needs the binary on every machine that builds workers, where today Mix fetches Packer as a path dependency.

## Rationale and alternatives

### Proposed design

The binary already has the artifact reader, the content-hash store and libbeam, so it can do the one thing no Elixir packer can: check that libbeam loads what it packed. `.app` files are the common ground between Mix, rebar3 and Gleam: every build tool writes them, and OTP's own release tooling trusts them. Shaking from bytecode makes shaking a property of BEAM, not of each language's compiler. It is also what makes the packer independent of Elixir.

### Keep the Elixir shaker

Mix projects would run `Packer.Shake` before handing modules to the binary, and Erlang and Gleam projects, whose closures are a few modules, wouldn't shake. This needs no rewriter, but it keeps two packers and keeps the format in both. It also keeps the Erlang compiler on the critical path of every Elixir deploy.

### Stop shaking

Content-addressed uploads already make an unchanged standard library free to upload again. What remains is load time: today a fresh Isolate loads every module of every version, and an unshaken Elixir closure has more than twice the modules and twelve times the bytes of a shaken one (RFD0003: 414 modules and 18.8 MB against 177 and 1.5 MB). If libbeam could share loaded code between Isolates, the way V8 shares compiled code through its code cache, unshaken deploys would be cheap and shaking would only save memory. That is the better end state for the runtime and worth an RFD in libbeam, but it is much larger, and shaking is needed until it exists.

### Let Mix describe the project

A `mix midgard.describe` task could print the applications, paths and toolchain as JSON for the binary to pack from. It would be exact for Mix, but rebar3 and Gleam would each need their own describer. `.app` files already carry the same information for all three.

### Do nothing

Elixir stays required for every worker, the format keeps two implementations, and the dev loop is written in Elixir against the binary.

## Prior art

- **`mix release`** and **relx** assemble releases from `.app` files: an application's `applications` decide what else ships.
- **ProGuard and R8** shrink JVM bytecode from entry points and keep rules. **Binaryen's `wasm-metadce`** removes unreachable WebAssembly functions and renumbers what refers to them. The bytecode shaker is the same idea for BEAM, with RFD0003's rules for dynamic calls.
- **`beam_lib:strip/1`** drops non-executable chunks; Packer already strips when it shakes.
- **wrangler and workerd** split building from running: wrangler bundles with esbuild and workerd only runs. Here one binary does both, because the packer needs the engine to check its output. The tooling, not the runtime, still compiles.

## Unresolved questions

### Before acceptance

- Shaking: from bytecode in Rust (proposed), `Packer.Shake` behind Mix, or no shaking and code sharing in libbeam instead?

### During implementation

- Finding the entry without `--entry`: a persisted attribute set by the SDKs (`use Midgard.Worker`, an Erlang `-midgard_worker` attribute), or `gleam.toml`.
- Whether `midgard dev` watches sources and runs the build, or watches build output and leaves building to an editor or `mix compile --watch`.
- How much of `genop.tab` the shaker should know: operand counts for every opcode, or only the opcodes that carry label, import, lambda and atom operands.

### Out of scope

- `midgard deploy` to the platform, and accounts.
- Pruning unused atoms and literals from shaken modules.

## Future possibilities

- Code sharing between Isolates in libbeam, which would make unshaken deploys as cheap as shaken ones.
- `midgard pack --why MODULE` and `--why MODULE:FUN/ARITY`, printing the path from the entrypoint, as shaking reports unknown-target sites today.
- Function-level content addressing (RFD0005, Harmony) on top of the bytecode reader, so a deploy loads only the functions that changed.
- A `midgard new` that scaffolds Erlang and Gleam workers without Mix.
