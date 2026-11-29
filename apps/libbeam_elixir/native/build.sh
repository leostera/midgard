#!/usr/bin/env bash
# Development-only build against libbeam, by default the one in this
# repository: Cargo builds libbeam's bundle, and the native host links it.
# A versioned native distribution/install target is required before
# publishing this Mix package.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
: "${LIBBEAM_SOURCE:=$(cd -- "$root/../.." && pwd)}"
source=$(cd -- "$LIBBEAM_SOURCE" && pwd)
dist="$source/target/libbeam-dist"
(cd "$source" && cargo run --release --locked --quiet -p libbeam-dist -- "$dist")
mkdir -p "$root/priv"
libraries=()
while IFS='=' read -r kind name; do
  case "$kind" in
    static) libraries+=("$dist/lib/lib$name.a") ;;
    dylib) libraries+=("-l$name") ;;
  esac
done < "$dist/lib/link.txt"
"${CXX:-c++}" -std=c++17 -O2 -I"$dist/include" \
  "$root/native/libbeam_host.cpp" "${libraries[@]}" \
  -o "$root/priv/libbeam_host"
printf 'Built %s/priv/libbeam_host\n' "$root"
