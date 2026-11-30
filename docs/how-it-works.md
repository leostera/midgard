# How Midgard works

The [README](../README.md) covers what Midgard does for you. This page covers
how it does it, and where to read more.

## Deploying to the demo

`mix midgard.deploy` builds your worker on your machine. Packer collects its
exact BEAM modules and compiled dependencies,
[tree-shakes](packer.md#tree-shaking) them down to the functions the worker
can reach, and writes a `.midgard` shipment with a checksummed manifest. The
CLI uploads it through a rate-limited edge Worker. The platform verifies the
manifest and checksums, admits the whole group of modules to libbeam, and only
then gives the worker a public URL. The edge keeps the exact shipment, and
verifies and admits it again after a restart. Nothing is compiled on the
server.

`mix packer.inspect --target current-core` checks a shipment statically before
you upload it. Passing that check doesn't prove a worker will run. The
artifact format and its invariants are [RFD0002](rfds/RFD0002-artifact-and-worker-contract.md);
tree shaking is [RFD0003](rfds/RFD0003-tree-shaken-worker-shipments.md).

## libbeam

Workers run on [libbeam](../libbeam/README.md), a BEAM runtime you embed as a
library, which lives in this repository. Each worker runs in its own Isolate,
with its own modules, processes and atoms, and its own memory and work
limits. libbeam runs a subset of OTP, so many libraries don't run yet. It
checks every module before admitting it, but it isn't a hardened sandbox: run
code you trust.

## The `midgard` binary

[`midgard`](../runtime/README.md) packs, serves and hot-swaps workers on your
own machines. It serves HTTP on its sockets and takes deploys through a
control API, uploading only the modules a new version adds. Its design is
[RFD0006](rfds/RFD0006-midgard-runtime.md), and packing in the binary is
[RFD0007](rfds/RFD0007-packing-in-the-midgard-binary.md).

To run the Elixir platform behind the demo on your machine, see
[the local platform](../apps/midgard_platform/README.md).

## Benchmarks

- [Deploys](../bench/README.md): from the deploy command to a live URL, on
  Midgard and on Cloudflare Containers.
- [Request latency](../bench/latency/README.md): paired requests to Midgard and
  to an equivalent Elixir app on Fly.io.
- [libbeam's scheduler](../bench/scheduler/README.md): throughput and latency
  as the worker pool grows.

## Design documents

Midgard's RFDs are in [`docs/rfds`](rfds), and libbeam's in
[`libbeam/docs/rfds`](../libbeam/docs/rfds). [RFD0008](rfds/RFD0008-one-repository.md)
explains why both live in one repository, and
[RFD0009](rfds/RFD0009-cargo-builds-libbeam.md) how Cargo builds libbeam.

## Repository layout

| Directory | What it holds |
| --- | --- |
| `apps/` | The Elixir SDK, the CLI, Packer, the platform, and libbeam's Elixir bindings |
| `packages/` | The Erlang and Gleam SDKs, and the rebar3 plugin |
| `libbeam/` | libbeam, its generators and its tests |
| `runtime/` | The `midgard` binary and libbeam's Rust bindings |
| `sites/` | [midgard.leostera.dev](https://midgard.leostera.dev) |
| `examples/` | Example workers in each language |
| `bench/` | Benchmarks and their results |
| `deploy/` | The runtime image behind the demo |

[RELEASING.md](../RELEASING.md) explains how the Hex packages are released.
