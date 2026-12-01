#!/usr/bin/env bash
# Builds worker/ with rebar3 and packs it, with the midgard binary, into the
# shipment the Durable Object bundles: src/generated/worker.bin.
# MIDGARD names the binary (default: midgard on PATH).
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
midgard="${MIDGARD:-midgard}"
cd "$here/worker"
mkdir -p _checkouts
ln -sfn ../../../../packages/erlang _checkouts/midgard
rebar3 compile
"$midgard" pack -o "$here/.build/worker.midgard" .
node "$here/scripts/shipment.mjs" "$here/.build/worker.midgard" "$here/src/generated/worker.bin"
