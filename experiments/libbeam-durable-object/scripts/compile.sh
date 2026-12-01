#!/usr/bin/env bash
# Compiles one libbeam or shim source for wasm64: compile.sh OBJECTS SOURCE.
set -euo pipefail
objects=$1 source=$2
libbeam=$(cd "$(dirname "$0")/../../../libbeam" && pwd)
object=$objects/$(basename "$source").o
[ "$object" -nt "$source" ] && exit 0
flags=(--target=wasm64-unknown-emscripten -O2 -DNDEBUG -Wall -Wextra -Werror -fwasm-exceptions -sUSE_ZLIB=1
  -I"$libbeam/include" -I"$libbeam/core" -I"$libbeam/generated/atoms" -I"$libbeam/generated/opcodes")
case $source in
  *.cpp) em++ -std=c++17 "${flags[@]}" -c "$source" -o "$object" ;;
  *) emcc -std=c11 "${flags[@]}" -c "$source" -o "$object" ;;
esac
