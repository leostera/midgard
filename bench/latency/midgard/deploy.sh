#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../../.." && pwd)"
WORKER_DIR="$ROOT_DIR/examples/hello_worker"

cd "$WORKER_DIR"
output="$(mix midgard.deploy 2>&1)" || { printf '%s\n' "$output" >&2; exit 1; }
printf '%s\n' "$output"
url="$(printf '%s\n' "$output" | sed -nE 's/.*(https:\/\/[^[:space:]]+\.midgard\.leostera\.dev\/?).*/\1/p' | tail -1)"
if [[ -n "$url" ]]; then
  printf '\nSet the isolate target with:\nexport ISOLATE_URL=%q\n' "$url"
fi
