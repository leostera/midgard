#!/usr/bin/env bash
# Builds libbeam host-driven (BEAM_HOST_DRIVEN: no threads, the caller runs
# the scheduler) with the shim and native/smoke.c, for this machine, into
# .build/native/smoke: the Durable Object's wasm build, minus wasm.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
libbeam=$(cd "$here/../../libbeam" && pwd)
objects=$here/.build/native
mkdir -p "$objects"
export libbeam objects
compile() {
  local source=$1 object=$objects/$(basename "$1").o
  local flags=(-O2 -DNDEBUG -DBEAM_HOST_DRIVEN=1 -Wall -Wextra -Werror
    -I"$libbeam/include" -I"$libbeam/core" -I"$libbeam/generated/atoms" -I"$libbeam/generated/opcodes")
  case $source in
    *.cpp) clang++ -std=c++17 "${flags[@]}" -c "$source" -o "$object" ;;
    *) clang -std=c11 "${flags[@]}" -c "$source" -o "$object" ;;
  esac
}
export -f compile
printf '%s\n' "$libbeam"/core/*.c "$libbeam"/src/*.cpp "$here"/native/isolate.c "$here"/native/smoke.c |
  grep -v platform_win32 |
  xargs -P "$(sysctl -n hw.ncpu 2>/dev/null || nproc)" -n 1 bash -c 'compile "$0"'
clang++ -o "$objects/smoke" "$objects"/*.o -lz
echo "built $objects/smoke"
