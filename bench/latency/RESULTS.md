# Latency benchmark results

**Bottom line:** In one controlled cold-start trial, Midgard returned the first correct response in 453 ms versus Fly's 2,776 ms—about **6.1× faster**. For warm/reused-connection requests, Fly's p50 was **24–35% lower** across the four cases; fresh-connection p50s were mixed and close. Fly also had recurring ~3.2–3.4 second p99 outliers. The cold result is one observation, not a percentile, and tail-latency attribution is unresolved.

Run date: 2026-10-24. These are end-to-end public HTTPS measurements from one macOS arm64 client running Node v26.11.0. Midgard used the `hello_worker` isolate; Fly used the regular Elixir/OTP 29 + Bandit release in `ord`.

## First correct response

One controlled cold trial was made with a fresh Midgard deployment URL and the single Fly Machine stopped before the run. Time is measured from benchmark start to the first correct `/hello` response; TTFB is also shown.

| Target | First-attempt TTFB | Time until correct | Attempts |
| --- | ---: | ---: | ---: |
| Midgard isolate | 446 ms | 453 ms | 1 |
| Fly container | 2,775 ms | 2,776 ms | 1 |

This is a single cold-start trial, not a percentile. It includes each provider's startup/routing behavior and should not be read as a runtime-only comparison.

## Steady-state request latency

50 samples per case/mode/target, concurrency 1, paced at one paired request every 2 seconds. Each response was checked against the expected bytes; all 400 requests per target were correct (0 errors, 0 response mismatches). The Fly deployment used one always-on Machine with HA spare creation disabled. Values below are **total response time in milliseconds**, formatted `p50 / p95 / p99`.

| Request | Connection mode | Midgard isolate | Fly container |
| --- | --- | ---: | ---: |
| `GET /hello` | Fresh connection | 296 / 367 / 903 | 281 / 355 / 3,311 |
| `GET /hello` | Reused connection | 214 / 400 / 445 | 163 / 388 / 3,236 |
| `POST /json` | Fresh connection | 305 / 684 / 843 | 336 / 1,187 / 3,294 |
| `POST /json` | Reused connection | 238 / 286 / 403 | 181 / 239 / 3,194 |
| `POST /echo` (0 B) | Fresh connection | 317 / 463 / 541 | 276 / 1,215 / 3,367 |
| `POST /echo` (0 B) | Reused connection | 203 / 223 / 381 | 132 / 3,162 / 3,240 |
| `POST /echo` (1 KiB) | Fresh connection | 327 / 380 / 634 | 331 / 3,273 / 3,363 |
| `POST /echo` (1 KiB) | Reused connection | 258 / 505 / 636 | 194 / 630 / 3,199 |

The p50s are broadly similar: Fly was faster on several reused-connection cases, while Midgard was faster on fresh JSON and nearly tied on fresh 1 KiB echo. However, Fly had recurring ~3.2–3.4 second tail outliers even with one always-on Machine; the cause was not isolated. Treat those p95/p99 values as observed end-to-end behavior, not application execution time. No maximum-throughput claim is made: the pair rate was deliberately limited to stay below the public Midgard endpoint's rate limit.

## Scope and caveats

- An earlier unpaced/concurrent exploratory run triggered HTTP 429 rate limits on Midgard. It was discarded; the successful paced run above is the reportable latency matrix.
- A 64 KiB `/echo` body returned HTTP 413 from Midgard, so that payload is excluded from comparable latency cases. `ECHO_SIZES` defaults to `0,1024`; larger sizes are optional boundary tests.
- The controlled cold-start sample is only one trial. A separate later idle probe took about 57 seconds for the isolate's first response while Fly was already warm; it was not paired under the same cold conditions and is excluded from the table.
- Fresh connections include DNS/TCP/TLS; reused connections do not. This compares the full providers, network paths, and two separate app implementations from one client location.

## Raw data

Each run is a JSONL file of every request and a `.summary.json` of its aggregates, in `results/`:

- `2026-10-24T03-01-43.890Z`: the steady-state table. Its first request is the 57-second idle probe above.
- `2026-10-24T03-19-55.579Z`: the cold trial.
- `2026-10-24T02-45-51.862Z`: an earlier paced run of the same matrix against the same isolate, not reported above.
