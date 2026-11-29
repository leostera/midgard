#!/usr/bin/env bash
# Build a linux/amd64 native host from two committed, reviewable source trees:
# this commit, whose libbeam it links (RFD0008), and the pinned Elixir. The
# context contains only git-archived files; it cannot absorb local secrets.
set -euo pipefail

here=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$here/../.." && pwd)
: "${ELIXIR_SOURCE:?Set ELIXIR_SOURCE to a checkout of elixir-lang/elixir}"
elixir_revision=13299af2b91a6aff7e430f25849f586c02b3231f
midgard_revision=$(git -C "$root" rev-parse --verify HEAD)

git -C "$ELIXIR_SOURCE" cat-file -e "${elixir_revision}^{commit}"

context=$(mktemp -d "${TMPDIR:-/tmp}/midgard-runtime.XXXXXXXX")
trap 'rm -rf -- "$context"' EXIT

for tree in midgard-source elixir-source; do
  mkdir -p "$context/$tree"
done
git -C "$root" archive "$midgard_revision" | tar -xf - -C "$context/midgard-source"
git -C "$ELIXIR_SOURCE" archive "$elixir_revision" | tar -xf - -C "$context/elixir-source"

image="midgard-runtime:${midgard_revision:0:12}"
printf 'Building %s with Elixir %s\n' "$image" "$elixir_revision"
docker buildx build --platform linux/amd64 --load \
  --build-arg "MIDGARD_SOURCE_COMMIT=$midgard_revision" \
  -f "$here/Dockerfile" -t "$image" "$context"
printf 'Built %s\n' "$image"
