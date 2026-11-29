#!/usr/bin/env bash
# Builds libbeam's //libbeam:dist (libbeam RFD0004) from this repository into
# runtime/.libbeam/dist, where libbeam-sys links it from (see .cargo/config.toml).
#
#   scripts/libbeam.sh
#
# BAZEL overrides the Bazel command, for example
#   BAZEL="bazel --output_user_root=/tmp/bazel" scripts/libbeam.sh
set -euo pipefail

runtime=$(cd -- "$(dirname -- "$0")/.." && pwd)
root=$(cd -- "$runtime/.." && pwd)
cache="$runtime/.libbeam"
bazel=${BAZEL:-bazel}

(cd "$root" && $bazel build --config=release //libbeam:dist)
bin=$(cd "$root" && $bazel info --config=release bazel-bin 2>/dev/null)

mkdir -p "$cache"
rm -rf "$cache/dist.tmp"
cp -R "$bin/libbeam/dist" "$cache/dist.tmp"
chmod -R u+w "$cache/dist.tmp"
describe=$(git -C "$root" rev-parse HEAD)
# What Bazel builds libbeam from. Bazel rewrites MODULE.bazel.lock as it
# builds; that isn't a source change.
inputs=(libbeam bazel beam BUILD.bazel MODULE.bazel .bazelrc .bazelversion)
if [[ -n "$(git -C "$root" status --porcelain --untracked-files=no -- "${inputs[@]}")" ]]; then
    describe="$describe-dirty"
fi
printf '%s\n' "$describe" > "$cache/dist.tmp/REVISION"
rm -rf "$cache/dist"
mv "$cache/dist.tmp" "$cache/dist"
echo "libbeam $describe -> $cache/dist"
