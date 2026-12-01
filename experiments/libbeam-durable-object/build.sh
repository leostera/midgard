#!/usr/bin/env bash
# Builds libbeam and native/isolate.c for wasm64 with Emscripten, host-driven
# (no threads), into src/generated/libbeam.{mjs,wasm}.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
libbeam=$(cd "$here/../../libbeam" && pwd)
out=${OUT:-$here/src/generated}
# MAXIMUM_MEMORY caps the wasm heap; a Durable Object has 128 MB in all.
maximum=${MAXIMUM_MEMORY:-96MB}
objects=$here/.build/objects
mkdir -p "$out" "$objects"

# An object is current when newer than its source; a header newer than the
# last link makes every object stale.
if [ -f "$out/libbeam.wasm" ] && [ -n "$(find "$libbeam/core" "$libbeam/include" "$libbeam/generated" -name '*.h' -newer "$out/libbeam.wasm" | head -1)" ]; then
  rm -f "$objects"/*.o
fi
printf '%s\n' "$libbeam"/core/*.c "$libbeam"/src/*.cpp "$here"/native/isolate.c |
  xargs -P "$(sysctl -n hw.ncpu 2>/dev/null || nproc)" -n 1 "$here/scripts/compile.sh" "$objects"

exports=_md_alloc,_md_free,_md_answer,_md_boot,_md_call,_md_code,_md_wait,_md_next_timer,_md_cancel,_md_result,_md_result_size,_md_release,_md_error,_md_memory
em++ --target=wasm64-unknown-emscripten -O2 -fwasm-exceptions -sUSE_ZLIB=1 \
  -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=web -sDYNAMIC_EXECUTION=0 -sFILESYSTEM=0 \
  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=16MB -sMAXIMUM_MEMORY=$maximum -sSTACK_SIZE=2MB \
  -sEXPORTED_FUNCTIONS=$exports -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString \
  --emit-tsd libbeam.d.mts -o "$out/libbeam.mjs" "$objects"/*.o
echo "libbeam.wasm: $(wc -c < "$out/libbeam.wasm") bytes, $(gzip -9 -c "$out/libbeam.wasm" | wc -c) gzipped"
