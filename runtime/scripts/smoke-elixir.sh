#!/usr/bin/env bash
# Packs examples/hello_worker with the Elixir on PATH, serves it with the
# midgard binary and checks its answers. The Elixir main workflow runs this
# every night, so a change in Elixir that libbeam can't run shows up there.
#
#   scripts/smoke-elixir.sh                       uses target/release/midgard
#   MIDGARD=path/to/midgard scripts/smoke-elixir.sh
set -euo pipefail

runtime=$(cd -- "$(dirname -- "$0")/.." && pwd)
example=$(cd -- "$runtime/../examples/hello_worker" && pwd)
midgard=${MIDGARD:-$runtime/target/release/midgard}
work=$(mktemp -d "${TMPDIR:-/tmp}/midgard-smoke.XXXXXX")
server=

finish() {
    local status=$?
    if [[ -n "$server" ]]; then
        kill -TERM "$server" 2>/dev/null || true
        wait "$server" 2>/dev/null || true
    fi
    if [[ $status -ne 0 && -f "$work/serve.log" ]]; then
        echo "--- midgard serve's log" >&2
        tail -n 50 "$work/serve.log" >&2
    fi
    rm -rf -- "$work"
}
trap finish EXIT

echo "$(elixir --short-version 2>/dev/null || elixir --version | tail -n 1) on OTP $(erl -noshell -eval 'io:put_chars(erlang:system_info(otp_release)), halt().')"
(
    cd "$example"
    mix local.hex --force --if-missing >/dev/null
    mix local.rebar --force --if-missing >/dev/null
    mix deps.get
    mix compile
)

# pack ends by loading the artifact and probing it with GET /.
"$midgard" pack "$example" -o "$work/hello.midgard"

printf '{"compatibilityDate":"2026-11-29","workers":{"hello":{"artifact":"hello.midgard"}}}\n' > "$work/midgard.json"
mkfifo "$work/stdout"
"$midgard" serve "$work/midgard.json" --listen 127.0.0.1:0=hello > "$work/stdout" 2> "$work/serve.log" &
server=$!
# Keep the read end open for as long as the server runs, so it never writes
# to a pipe nobody reads. Its first line says it is ready and where.
exec 3< "$work/stdout"
read -r -t 120 ready <&3 || { echo "midgard serve didn't get ready" >&2; exit 1; }
address=$(printf '%s' "$ready" | sed -E 's/.*"address":"([^"]+)".*/\1/')
echo "serving on http://$address"

failures=0
expect() { # expect WANT CURL_ARGS...
    local want=$1 got
    shift
    got=$(curl -sS --max-time 30 "$@" 2>&1) || true
    if [[ "$got" == "$want" ]]; then
        echo "ok    curl $*"
    else
        echo "FAIL  curl $*: wanted $want, got $got" >&2
        failures=$((failures + 1))
    fi
}
expect 'Hello, Elixir!' "http://$address/hello?name=Elixir"
expect '{"greeting":"Hello, Elixir!\n"}' -X POST -H 'content-type: application/json' -d '{"name":"Elixir"}' "http://$address/json"
expect 'echo' -X POST -d 'echo' "http://$address/echo"
expect '404' -o /dev/null -w '%{http_code}' "http://$address/nowhere"
[[ $failures -eq 0 ]]
