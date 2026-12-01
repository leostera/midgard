# RFD0011 - The control plane UI

- Feature Name: `midgard-ui`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-11-30
- Updated: 2026-11-30

## Summary

`midgard ui` opens a web UI for a running midgard. It shows the runtime's workers live: their versions, limits, traffic and memory. It lets you send a worker a request, call any of its functions, advance its virtual time and remove it. It is one more client of the control API (RFD0006): the binary serves it from assets embedded in it, on a loopback address, with a one-time token, and forwards its requests to the control API. It works the same with a Unix-socket control API, a local one or a remote one, and the browser never holds the control token. The control API gains an event stream, so the UI shows deploys, restarts and failures as they happen. `midgard serve --ui` and `midgard dev --ui` open the same UI for their own runtime.

## Motivation

Seeing what a midgard is doing means reading JSON or logs today:

- **The state is there, but only as JSON.** `GET /v1/workers` reports each worker's state, version, entrypoint, limits, in-flight and queued requests, memory against its limit, and counters for requests, failures, timeouts, overloads and restarts. Reading it means `curl` and `jq`, again and again.
- **Nothing pushes.** Counters only change when polled. Deploys, restarts and failures go to stderr as `tracing` events, so an operator watching a deploy watches logs.
- **Acting is a command line.** Calling a worker means building a `midgard.bytes.v1` frame by hand for `POST /v1/workers/{name}/call/{module}/{function}`. Removing a worker or advancing virtual time are `curl` commands with nothing to confirm them.
- **The dev loop is blind.** `midgard dev` prints a line per build, but not which requests failed or how close the worker is to its memory limit.

## Goals

- Everything the control API shows and does, in a browser, live, and on screen within a second of opening.
- No new privilege: the UI does exactly what the control API's token allows, and adds no way around it.
- Every control listener works: a Unix socket, local TCP, and remote TCP with a token.
- It ships inside the binary, and building the binary needs no JavaScript toolchain.
- Dense and keyboard-first, with real URLs and stable ordering (leo-product-design).

## Non-goals

- Accounts, teams, billing: the hosted dashboard is RFD0004's.
- Several runtimes in one view, a fleet.
- Deploying from the browser. Deploys come from `midgard deploy`, `midgard dev` and CI.
- Storing metrics over time. The UI shows what the runtime holds in memory.
- Replacing logs.

## Guide-level explanation

### Opening it

```console
$ midgard serve midgard.json --control unix:/run/midgard/control.sock
$ midgard ui --control unix:/run/midgard/control.sock
control plane on http://127.0.0.1:61234/ (opened in your browser)
```

A remote runtime works the same, with its token: `MIDGARD_CONTROL_TOKEN=… midgard ui --control 10.0.0.5:9000`. While developing, `midgard dev --ui` opens it for the dev runtime, with no control listener at all.

The URL carries a one-time token. The first page load trades it for a cookie and drops it from the address bar; a copied URL is useless.

### What you see

- **`/`, the runtime.** One line of facts: version, uptime, Engine threads, modules stored. Under it, one row per worker, sorted by name: state, version, language, requests per second, failures, timeouts, overloads, in-flight and queued requests, and memory as a bar against its limit. Rows update in place, without reflowing. `j`/`k` move, `Enter` opens, `/` filters.
- **`/workers/hello`, a worker.** Its state at the top, with the actions next to it: Send request, Call, Advance time (virtual clocks only) and Remove. Below: the version and when it was deployed, the entrypoint, its limits, its counters, its memory, and its recent events.
- **`/workers/hello/request`.** A method, a path, headers and a body. The UI encodes the `midgard.bytes.v1` frame (RFD0002), calls the entrypoint, and shows the status and body that came back, with the time it took. `Call` does the same for any binary arity-one function, showing input and output as text or hex.
- **`/events`.** Deploys, removals, restarts, failures, timeouts and overloads as they happen, filterable by worker and kind.

Remove asks first, and says what happens: "hello has 3 requests in flight. They finish, then hello stops serving."

## Reference-level explanation

### Architecture and boundaries

```text
browser ── HTTP + cookie ──▶ midgard ui (loopback) ── control API + token ──▶ midgard serve
                              embedded assets                                 /v1/*
```

`midgard ui` is a small HTTP server in the binary, using the same hyper stack as `serve`. It serves the embedded assets and forwards `/api/*` to `/v1/*` on the control API, adding the control token itself. With `--ui`, `serve` and `dev` run the same server in-process and forward to their own control handlers, without a socket in between. The UI is a client; the control API stays the only way to read or change a runtime.

### The event stream

`GET /v1/events` is a Server-Sent Events stream, the one addition to the control API. Each event is one JSON object:

```json
{"seq": 812, "atMs": 1764470000123, "kind": "restart", "worker": "hello", "version": "8b7df5a64a05", "reason": "memory_limit"}
```

- **Kinds:** `deploy`, `remove`, `restart`, `failure`, `timeout`, `overloaded`, and `stats`. A `stats` event carries one worker's counters, in-flight and queued requests and memory, at most once a second per worker and only when something changed. The UI's live table runs on these, without polling.
- **Replay:** the runtime keeps the last 1,000 events in memory. A client that reconnects with `Last-Event-ID` gets what it missed, or a `gap` event when that is older than the buffer.
- **Backpressure:** every subscriber has a bounded queue. A subscriber that falls behind loses events and receives a `dropped` event with the count. The Engine thread only appends to the buffer and never waits for a subscriber.

Individual requests aren't events: at real traffic they would be most of the stream. Request counts arrive in `stats`, and failed requests as `failure`, `timeout` and `overloaded`.

### Security

The UI can do whatever the control API can, which is everything, so it is guarded like the control API:

- It listens on a loopback address unless `--listen` says otherwise.
- The one-time token in the printed URL is 32 random bytes. The first request with it gets a session cookie (`HttpOnly`, `SameSite=Strict`, `Path=/`) and a redirect that drops it; the token then stops working. Every other request needs the cookie.
- A request whose `Host` isn't the address the UI listens on is refused, so a malicious page can't reach it through DNS rebinding.
- The control token stays in the `midgard ui` process. Script in the page, even injected script, can't read it.
- The assets are embedded and served with `Content-Security-Policy: default-src 'self'`; nothing loads from elsewhere.
- Every action is one control API request, logged under `midgard::control` like any other.

### The assets

The UI lives in `runtime/ui/`: TypeScript, React and Vite, as `sites/midgard.leostera.dev` uses. Its built output is checked in under `runtime/ui/dist/` and embedded with `include_bytes!`, the way libbeam's generated sources are checked in (RFD0009): `cargo build`, `cargo install` and crates.io users need no JavaScript toolchain. `bun run build` regenerates it, and CI rebuilds it and fails when the checked-in output differs. The budget is 150 KB compressed.

### Invariants

- The browser never receives the control token.
- Every UI action maps to exactly one control API request.
- Reading the event stream never blocks or slows the Engine thread.
- Closing the browser, or `midgard ui`, changes nothing in the runtime.
- The checked-in assets are exactly what `runtime/ui/` builds.

### Compatibility

`GET /v1/events` is additive; no existing endpoint changes. Against a runtime without it, the UI polls `GET /v1/workers` once a second and shows no events.

### Rollout and validation

1. `GET /v1/events`, tested through the control API: replay, gaps, a subscriber falling behind, and an Engine thread that never waits.
2. `midgard ui`: the token exchange, the cookie, the `Host` check, forwarding, and the embedded assets, each tested over real sockets.
3. Two or three visual directions for the runtime and worker screens, chosen before the screens are built.
4. The screens, tested end to end with Playwright against a real `midgard serve`: keyboard navigation, live updates, sending a request, and confirming a removal.
5. `--ui` for `serve` and `dev`.

## Drawbacks

- **A JavaScript toolchain for UI changes,** and checked-in build output whose diffs nobody reads. CI's rebuild keeps it honest, not readable.
- **A second HTTP server in the binary,** with its own authentication to get right.
- **The binary grows** by the assets, up to the 150 KB budget.
- **The event stream is new state in the runtime:** a buffer, subscribers and sampling, each a place for bugs.

## Rationale and alternatives

### Proposed design

A separate loopback server keeps the control API unchanged and the control token out of the browser, and it reaches every kind of control listener.

### Serve the UI from the control listener

The simplest design: `GET /` on the control API returns the UI. But browsers can't connect to a Unix socket, which is the default and the safest listener, and the page would hold the control token, so any script injected into it would have full control. Rejected.

### A terminal UI

A `k9s`-style `midgard top` works over SSH and needs no browser. It's a good complement, but it can't show a request form or a memory bar as well, and the binary would carry a second UI either way. Left as a future possibility.

### Metrics for Prometheus and Grafana

A `/metrics` endpoint would put midgard into dashboards operators already have, with history. It shows numbers but can't send a request or remove a worker. It complements this UI; it doesn't replace it.

### Plain HTML and JavaScript, without a build

No toolchain at all. But a dense, live, keyboard-driven UI is a real application, and the site already builds one with React and Vite.

### Do nothing

Operators keep `curl`, `jq` and logs, and `midgard dev` stays blind to failures.

## Prior art

- **Phoenix LiveDashboard:** a dashboard embedded in the application it shows, mounted behind the application's own authentication. Elixir developers know it; this is the same idea for a midgard.
- **Jupyter:** a loopback server whose printed URL carries a one-time token, exchanged for a cookie. `midgard ui` opens the same way.
- **k9s:** live, dense tables over an API, driven entirely from the keyboard. The runtime screen borrows its navigation.
- **The Cloudflare Workers and Fly.io dashboards:** status at the top, actions next to it, recent events below.

## Unresolved questions

### Before acceptance

- A separate `midgard ui` (proposed) or the UI served on the control listener?
- Should the stream carry every request, opt-in, for the dev loop, or only the aggregates proposed here?
- The site's look, shared with midgard.leostera.dev, or one of its own?

### During implementation

- How many events to keep, and whether per worker or per runtime.
- How `Call` shows output that is neither text nor short.
- Whether `midgard dev` opens the UI by default.

### Out of scope

- A fleet view, the hosted dashboard, deploying from the browser, metrics history.

## Future possibilities

- Rolling back to the previous version, whose modules the store still holds.
- A deploy's diff: which modules changed.
- `GET /metrics` for Prometheus.
- Processes and memory inside an Isolate, as Observer shows them, if libbeam exposes them.
- `midgard top`, the same screens in a terminal.
