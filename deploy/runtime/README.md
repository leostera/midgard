# Native runtime image: staging prerequisite

`build-image.sh` creates a `linux/amd64` image from **git-archived tracked
sources only**: the platform and the libbeam of the same commit, the Elixir
compiler/runtime pinned to `13299af2b91a6aff7e430f25849f586c02b3231f`,
and the OTP 29.1.2 base image to
`hexpm/elixir@sha256:8c1b44690f7b337328869b7bcfa5b5ecc816d63f8cca57467177b6d84cca8565`.
The image tag is the Midgard source commit; no credential or working-tree file
enters the build context. The manually dispatched `Build runtime image` GitHub
Actions workflow builds on an amd64 runner, deploys `hello_worker` to the
image as a smoke test, and uploads the image as a one-day artifact. Download it with `gh run download`,
load it with `docker load`, then publish it with `cf containers push` before
updating the edge image's pinned base digest.

For overlay-only changes (`apps/midgard_platform`, Packer), build
`edge-http/build-image.sh` locally, `cf containers push -t midgard-http:<tag>`,
and point `sites/midgard.leostera.dev/cloudflare.config.ts` at the pushed
digest. Durable Object containers have no rollouts: after the site deploy,
the platform notices the changed image on its next restore, replaces the
running container, and re-admits every stored shipment. Expect about a minute
before `cf containers applications instances list` shows the new image.

```sh
ELIXIR_SOURCE=/path/to/elixir deploy/runtime/build-image.sh
```

**Not a public deployment:** this image only establishes that the native
backend can be built for Linux. The application still binds to loopback,
requires a local Docker daemon to compile uploaded source (not included in
this image), and retains drafts/shipments on an ephemeral filesystem. Do not
route public creation, editing, or invocation traffic to it. A separate
untrusted compiler job, per-worker runtime isolation, durable Artifacts-backed
state, recovery, and abuse controls are required first.

On macOS/arm64, OrbStack's emulation currently fails to start the pinned
amd64 OTP VM (`prim_tty`/`erlang:nif_error`); use the amd64 CI workflow rather
than treating that as evidence about native Linux runtime compatibility.
