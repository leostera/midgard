#!/usr/bin/env bash
# Builds libbeam's //libbeam:dist (libbeam RFD0004) into runtime/.libbeam/dist,
# where libbeam-sys links it from (see .cargo/config.toml).
#
#   scripts/libbeam.sh                       clone libbeam at LIBBEAM_REVISION
#   LIBBEAM_SOURCE=~/src/libbeam scripts/libbeam.sh   use that checkout as it is
#
# BAZEL overrides the Bazel command, for example
#   BAZEL="bazel --output_user_root=/tmp/bazel" scripts/libbeam.sh
set -euo pipefail

runtime=$(cd -- "$(dirname -- "$0")/.." && pwd)
revision=$(tr -d '[:space:]' < "$runtime/LIBBEAM_REVISION")
cache="$runtime/.libbeam"
bazel=${BAZEL:-bazel}

if [[ -n "${LIBBEAM_SOURCE:-}" ]]; then
    source=$(cd -- "$LIBBEAM_SOURCE" && pwd)
    actual=$(git -C "$source" rev-parse HEAD)
    if [[ "$actual" != "$revision" ]]; then
        echo "note: $source is at $actual, not the pinned $revision" >&2
    fi
else
    source="$cache/src"
    if [[ ! -d "$source/.git" ]]; then
        git clone --quiet --filter=blob:none https://github.com/leostera/libbeam "$source"
    fi
    if ! git -C "$source" cat-file -e "$revision^{commit}" 2>/dev/null; then
        git -C "$source" fetch --quiet origin
    fi
    # The clone is ours: drop what a previous build rewrote (MODULE.bazel.lock).
    git -C "$source" checkout --quiet --force --detach "$revision"
fi

(cd "$source" && $bazel build --config=release //libbeam:dist)
bin=$(cd "$source" && $bazel info --config=release bazel-bin 2>/dev/null)

mkdir -p "$cache"
rm -rf "$cache/dist.tmp"
cp -R "$bin/libbeam/dist" "$cache/dist.tmp"
chmod -R u+w "$cache/dist.tmp"
describe=$(git -C "$source" rev-parse HEAD)
# Bazel rewrites MODULE.bazel.lock as it builds; that isn't a source change.
if [[ -n "$(git -C "$source" status --porcelain --untracked-files=no -- . ':!MODULE.bazel.lock')" ]]; then
    describe="$describe-dirty"
fi
printf '%s\n' "$describe" > "$cache/dist.tmp/REVISION"
rm -rf "$cache/dist"
mv "$cache/dist.tmp" "$cache/dist"
echo "libbeam $describe -> $cache/dist"
