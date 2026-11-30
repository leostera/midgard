# Isolate vs. regular-container latency

This benchmark compares the *same HTTP contract* served by a Midgard isolate and a regular Fly.io Elixir container. The client sends paired requests from one machine, close together in time, so the two targets see nearly identical network conditions. It measures the request path—not build time or deploy time.

Set up the two systems under test with [`midgard/README.md`](midgard/README.md) and [`fly/README.md`](fly/README.md). Midgard reuses `examples/hello_worker`; Fly runs a normal Elixir/OTP + Bandit service. These are equivalent routes and responses, but distinct app implementations, so results measure the end-to-end provider and app stack—not just VM execution speed. The collected run and its caveats are in [`RESULTS.md`](RESULTS.md).

In one controlled cold-start trial, Midgard returned the first correct response in **453 ms**, versus **2,776 ms** for Fly (about **6.1× faster**). For steady-state requests over reused connections, Fly's p50 was **24–35% lower** across the tested routes; fresh-connection p50s were mixed and close. Fly also showed recurring ~3.2–3.4 s p99 outliers. See [`RESULTS.md`](RESULTS.md) for the full table and limitations; the cold-start result is a single trial.

## What it measures

`benchmark.mjs` runs these representative requests:

- `GET /hello?name=latency`: small response / minimal handler work
- `POST /json`: JSON decode + encode
- `POST /echo`: 0 B and 1 KiB request/response bodies by default. Override with `ECHO_SIZES=0,1024`; larger sizes are an optional boundary test, not included by default because Midgard's public runtime rejects 64 KiB bodies with HTTP 413.

The runner preflights both targets and warms their runtimes before measuring, so `fresh` means a fresh TCP/TLS connection—not a cold app or machine. Each case then runs with fresh TCP/TLS connections and with connection reuse, at concurrency 1 and 8 by default. `REQUEST_INTERVAL_MS` can pace request pairs to stay below public-runtime rate limits; keep concurrency low for the shared public demo. Before preflight or warm-up, it measures time from benchmark start until each provider returns the expected HTTP 200 response body, including retries; the first attempt TTFB and attempt count are also recorded. This is a cold-start measurement only if the isolate has not been called and the Fly Machine is stopped/idle before starting the script.

Per-request JSONL includes status, bytes, expected-body correctness and SHA-256, DNS/TCP/TLS setup phases when available, TTFB, total time, and errors. The runner checks paired status/body equality, excludes incorrect responses from latency percentiles, and exits nonzero for mismatches or failed requests. Aggregates report mean, p50/p90/p95/p98/p99/max, error rate, successful requests/second, paired Fly-minus-isolate p50, and the p50 ratio. Warm/keep-alive results reduce repeated connection setup; fresh-connection results include DNS/TCP/TLS setup when observable.

Both targets must return equivalent status codes and response bytes for each case. `examples/hello_worker` is the Midgard implementation; `fly/` provides a full regular Elixir/OTP + Bandit app with matching routes. This is intentionally a provider-level comparison. For a runtime-only experiment, serve the *same packed worker artifact* behind a container adapter such as `bench/container/midgard_http.erl` instead of comparing separate app implementations.

## Run against deployed endpoints

```sh
ISOLATE_URL='https://your-isolate-url/' \
FLY_URL='https://your-app.fly.dev/' \
node bench/latency/benchmark.mjs
```

The URLs should be the public HTTPS entrypoints; the runner appends each case path to any existing path prefix. Fly's usual URL is `https://<app>.fly.dev/`. Results are written under `bench/latency/results/`; commit the runs a report cites.

Tune workload size with environment variables:

```sh
SAMPLES=50 CONCURRENCY=1 MODES=fresh,warm REQUEST_INTERVAL_MS=1000 \
ECHO_SIZES=0,1024 FIRST_REQUEST_TIMEOUT_MS=180000 \
ISOLATE_URL='https://…/' FLY_URL='https://…/' \
node bench/latency/benchmark.mjs
```

Use a conservative first run. This creates `samples × concurrency levels × connection modes × cases × 2 targets` steady-state requests, plus first-request retries and warm-ups; avoid high request rates against the public demo. Run both endpoints from the same host and region, avoid other heavy traffic, and repeat at different times. Keep failed/non-2xx requests in the raw log and treat an error rate above zero as a failed run, not as latency data.

## Cold starts are a separate experiment

A fresh TCP/TLS connection is **not** a cold runtime. Measure startup separately from the steady-state matrix:

1. Deploy a fresh isolate URL and a fresh container image/version before each paired run.
2. Start timing immediately before the first request to each URL; record deploy-ready time separately from first-request TTFB.
3. For container restart tests, destroy/stop its instance before the request (the existing Cloudflare container bench exposes `/__stop`). For an isolate, use a fresh deployment/URL; do not assume an HTTP request can reset it.
4. Run multiple independent cold trials, then report median and p95 first-request TTFB and `deploy-ready → first successful response` separately.

Cloudflare Containers rollouts and Midgard's immutable isolate deployments have different provisioning lifecycles. Keep deploy/provision latency in a separate table from request latency; otherwise the comparison mixes unrelated costs. The runner measures first-correct-response time from its own start, but does not automate deployment or cold resets; only call that result a cold start when both targets were deliberately left fresh/idle. It also does not yet include runtime-specific CPU routes.

## Interpretation and caveats

- `warm` uses persistent HTTPS agents; `fresh` opens new connections. Compare like with like and report both.
- Requests to the two origins are issued as pairs, not in separate full-duration runs. This reduces time-of-day and network drift.
- DNS/TCP/TLS phase values may be null for reused sockets or when the platform/client does not expose that phase. TTFB and total time remain the primary metrics.
- p95/p99 need many samples. With the small default sample count, use p50 for exploration only; increase `SAMPLES` for a report and run several independent sessions.
- This tests one client vantage point. Repeat from representative regions if global user latency matters.
- Keep runtime, handler, response, request size, and deployment version fixed. Record the git revision, artifact/image digest, region/network, and date alongside any published result.
