# RFD0005 - Function-addressed BEAM PoC

- Feature Name: `midgard-function-addressed-beam-poc`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-11-26
- Updated: 2026-11-26

## Summary

Explore a small content-addressed function graph that compiles each immutable definition into its own exact-name BEAM module. A name manifest points to a function hash; calls compile against dependency hashes; a deployment delta carries only object hashes the receiver does not already store. A new version still loads its complete reachable BEAM closure into a fresh libbeam Isolate before it can serve. This is a local PoC of function identity and differential transfer—not a Unison implementation, hot code replacement, a new Midgard artifact contract, or a serverless requirement.

## Motivation

A developer friend wants Unison-like properties on the BEAM: code identified by content, names as a separate mapping, and small differential updates. The desired runtime can be a fast-booting BEAM process rather than a serverless platform.

Midgard currently treats an artifact as an exact-name set of BEAM modules, and libbeam admits a whole module group atomically. Neither currently models a function as an independently addressable object. This PoC asks whether function identity can sit above ordinary BEAM modules without changing libbeam's execution contract.

## Goals

- Give a function a stable content hash that changes when its body or a referenced function changes.
- Keep human names and the entrypoint outside the function hash.
- Demonstrate a second version reusing unchanged BEAM objects and sending only missing objects.
- Execute both versions in fresh libbeam Isolates and compare their observable outputs.
- Keep the experiment local, narrow, and independent of published packages or Midgard's deployment service.

## Non-goals

- Reimplement Unison's language, typechecker, editor, namespace database, causal history, or ability to rename definitions without changing their identity.
- Change `midgard.beam` manifests, Packer's artifact verifier, live deployment, or Midgard's public URLs.
- Mutate a running Isolate or claim per-function hot swapping. libbeam's current module-group admission is pre-start and immutable for an Isolate's lifetime.
- Support recursive definitions, arbitrary BEAM, effects, capabilities, or general OTP applications.
- Make the compiler, code store, or libbeam a security boundary for untrusted source.

## Guide-level explanation

The prototype language has only binary-valued functions with two body forms: a literal binary, or a call to one other named function. Consider a program where `main` calls `message`, plus unchanged `health` and `health_alias` roots:

```text
message      = "hello v1"
main         = message()
health       = "ok"
health_alias = "ok"
```

The compiler hashes normalized body; a call's normalized body contains the referenced function hash. The manifest separately maps `main`, `message`, `health`, and `health_alias` to hashes. Each hash names a generated BEAM module. Since the two health definitions have equal content, both names map to one object. If `message` changes to `"hello v2"`, `message` and its transitive caller `main` get new hashes; both health names keep their old hash and BEAM bytes. The delta contains two objects, not the unchanged one. The new manifest points at the new `main` while the receiver retains health.

At execution, the receiver combines cached and new objects, loads the complete closure into a fresh Isolate, then invokes the hash-named entrypoint. This is differential storage/transfer, not an in-place upgrade of a live BEAM.

## Reference-level explanation

### Architecture and boundaries

- A tiny closed definition model is the source of truth for this experiment. It is not parsed from Elixir or Erlang source.
- The compiler resolves dependencies first, hashes normalized definitions, and emits one module per unique function hash.
- The manifest maps display names and declared roots to hashes, and declares the complete closure.
- A delta compares each semantic function hash and its compiled BEAM bytes. The simulated receiver reuses byte-identical prior objects and carries missing or different bytes.
- The libbeam adapter loads the resulting full closure into one fresh Isolate and invokes its `run/1` entrypoint. Midgard's existing artifact and deployment paths are untouched.

### Data model and interfaces

A definition is `FunctionDefinition{name, body}` where `body` is `BinaryLiteral(bytes)` or `Call(function_name)`. Its identity is:

```text
SHA-256(encode("midgard.function.v1", binary_arity_1, normalized_body))
```

`normalized_body` contains no source line information or display name. A call contains the callee's content hash, not its name. The generated module identity is derived from the full hash; each module exports the same `run/1` function. The manifest maps root and display names to hashes, lists hash-to-hash dependencies, records compiler provenance, and records a separate SHA-256 of each compiled BEAM; it, not the BEAM module table, provides name resolution.

A version delta contains the new manifest and only objects whose BEAM bytes are absent or differ in the receiver's content store. Deleted names disappear from the new manifest but do not immediately delete shared objects; garbage collection is outside this PoC.

### Lifecycle and failure semantics

1. Reject missing roots/references, recursive cycles, and unsupported body forms before emitting an artifact.
2. Resolve and hash the reachable graph from the entrypoint and additional roots.
3. Compile all unique function objects deterministically; reject any compiler error or module/hash mismatch.
4. Validate every manifest hash has exactly one object and every call reference resolves in the declared closure.
5. Compute the object delta against the previous artifact.
6. Build a fresh Isolate, load its complete closure atomically, invoke the entrypoint, then stop and reclaim the Isolate.

A failed compile, validation, load, or invocation does not mutate the previous artifact or its Isolate. A caller never sees a half-loaded version.

### Invariants

- A function hash depends on its normalized body and fixed binary `run/1` interface; normalized calls carry direct dependency hashes.
- Display names and root selection do not affect function identity.
- Equal definitions with equal dependencies have the same hash and share one BEAM object, even when exposed under different names.
- Every call in a manifest resolves to exactly one object in its transitive closure.
- The receiver retains old objects while any retained manifest references them.
- Each running version owns a separate Isolate; promotion is a routing decision only after admission succeeds.

### Compatibility and migration

There is no migration: the PoC emits a separate experimental format and does not change current Midgard artifacts. A future production format would need an explicit version, content hash algorithm, compiler/runtime profile, verification rules, storage ownership, and backward-compatible rollout plan. Ordinary Packer artifacts remain module-addressed and unchanged.

### Security, privacy, and observability

The compiler and generated BEAMs run locally and are trusted. Hashes establish identity and integrity, not safety. A production receiver must validate hash-to-bytes, enforce size and resource budgets, and apply libbeam's own admission policy. The PoC verifies the manifest's references and BEAM digests, and reports object counts and bytes for the delta; it makes no latency or bandwidth claim.

### Rollout and validation

After building the native host, run:

```sh
cd apps/libbeam_elixir && mix run ../../bench/unison_beam_poc.exs
```

The script builds two revisions; confirms `health` retains its hash and bytes and `health_alias` maps to the same hash; confirms changing `message` changes both `message` and `main`; shows that only the two new objects appear in the delta; loads both full closures into separate Isolates; and verifies `main` returns the expected revision-specific bytes. No package is published and no deployment endpoint is called.

## Drawbacks

- One BEAM module per function is artificial and increases module metadata and load overhead; this experiment does not claim it is the right production representation.
- The BEAM entrypoint is still a whole immutable function-module graph. Differential transfer does not reduce the closure that libbeam must admit for each fresh Isolate.
- Names, dependency hashes, compiler identity, and artifact compatibility need careful separation. Hashing compiler output would make identity toolchain-dependent; hashing syntax alone needs a canonical encoding contract.
- Recursive functions require strongly connected component hashing or a different fixed-point identity scheme.
- Hash-derived module atoms and many tiny modules may hit runtime-specific resource or performance limits.

## Rationale and alternatives

### Proposed design

Use immutable hash-named modules as an adapter between function-addressed definitions and libbeam's existing exact-name BEAM loader. This is the smallest end-to-end test of dependency invalidation and object reuse without changing libbeam.

### Simpler or narrower approach

Hash each whole BEAM module and send modules absent from a previous artifact. That aligns directly with Packer today, but cannot answer whether function-level dependency invalidation and sharing are practical.

### Other alternatives considered

- **Interpret a canonical AST in one stable BEAM module:** avoids hash-derived atoms and tiny module overhead, but measures interpreter dispatch rather than ordinary BEAM execution.
- **Hot-load changed functions into one live Isolate:** attractive for updates, but contradicts the current libbeam load-before-start contract and introduces upgrade/state migration semantics.
- **Rewrite Packer's artifact format now:** would couple the experiment to package compatibility and deployment before proving the identity model.

### Do nothing

Midgard continues shipping immutable module-addressed artifacts. The friend gets no evidence that a content-addressed function layer maps cleanly onto the BEAM or libbeam.

## Prior art

- **Unison:** motivates content identity separated from human names. This PoC borrows only that mental model, not Unison's typechecking, namespace, or editing semantics.
- **RFD0002:** defines Midgard's current exact-name module artifacts and intentionally leaves runtime execution contracts separate.
- **RFD0003:** demonstrates that function-level reachability can matter for shipment size, while preserving BEAM module identity. The PoC asks a separate question: whether function identity can become an object boundary.
- **libbeam:** admits exact-name BEAM module groups atomically before Isolate start; this makes fresh-Isolate promotion the honest first execution model.

## Unresolved questions

### Before acceptance

- Is a local experiment useful enough to justify any production follow-up, given that the friend wants a normal fast-boot BEAM rather than serverless hosting?

### During implementation

- Which canonical encoding and compiler version metadata make hashes reproducible across OTP releases?
- How do the actual atom table, module count, admission time, and memory behave as the function count grows?
- Should the demo measure bytes sent, bytes admitted, cold boot time, or all three?

### Out of scope

- Distributed codebase synchronization, typechecking, abilities/effects, name resolution UX, live process migration, and persistent state upgrades.

## Future possibilities

If the PoC succeeds, a separate proposal could explore content-addressed function objects in Packer's artifact cache and immutable version manifests in Midgard. A non-serverless mode could simply run one or more long-lived libbeam Engines that boot worker Isolates quickly; deployment and serving topology remain independent choices.
