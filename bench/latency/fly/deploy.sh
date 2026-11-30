#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
APP="${FLY_APP:-}"
FLY_BIN="$(command -v fly || command -v flyctl || true)"

if [[ -z "$FLY_BIN" ]]; then
  printf 'Install the Fly.io CLI (flyctl) before deploying this target.\n' >&2
  exit 1
fi
if [[ -z "$APP" ]]; then
  printf 'Set FLY_APP to an app name you own, then rerun this script.\n' >&2
  exit 1
fi
if ! command -v docker >/dev/null 2>&1 || ! docker info >/dev/null 2>&1; then
  printf 'A running Docker-compatible engine is required for the local image build.\n' >&2
  exit 1
fi

cd "$HERE"
OTP_RELEASE="$(elixir -e 'IO.write(System.otp_release())')"
if [[ "$OTP_RELEASE" != "29" ]]; then
  printf 'This release image requires host Erlang/OTP 29 (found %s).\n' "$OTP_RELEASE" >&2
  exit 1
fi
MIX_ENV=prod mix deps.get --only prod
MIX_ENV=prod mix release latency_fly --overwrite

BUILD_CONTEXT="$(mktemp -d /tmp/midgard-latency-fly.XXXXXX)"
trap 'rm -rf "$BUILD_CONTEXT"' EXIT
mkdir "$BUILD_CONTEXT/release"
cp -R _build/prod/rel/latency_fly/. "$BUILD_CONTEXT/release/"

"$FLY_BIN" deploy "$BUILD_CONTEXT" \
  --config "$HERE/fly.toml" \
  --app "$APP" \
  --local-only \
  --ha=false \
  --yes
printf '\nSet the Fly target with:\nexport FLY_URL=%q\n' "https://$APP.fly.dev/"
