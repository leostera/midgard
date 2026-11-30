#!/usr/bin/env node
import { createHash } from "node:crypto";
import fs from "node:fs";
import https from "node:https";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const isolateUrl = process.env.ISOLATE_URL;
const flyUrl = process.env.FLY_URL;
const samples = Number(process.env.SAMPLES ?? 40);
const firstRequestTimeoutMs = Number(process.env.FIRST_REQUEST_TIMEOUT_MS ?? 180_000);
const concurrencies = parseList(process.env.CONCURRENCY ?? "1,8").map(Number);
const modes = parseList(process.env.MODES ?? "fresh,warm");
const echoSizes = parseList(process.env.ECHO_SIZES ?? "0,1024").map(Number);
const requestIntervalMs = Number(process.env.REQUEST_INTERVAL_MS ?? 0);
const outputDir = path.resolve(process.env.RESULTS_DIR ?? path.join(here, "results"));

if (!isolateUrl || !flyUrl) {
  console.error("Set ISOLATE_URL and FLY_URL to the matching HTTPS endpoints.");
  process.exit(2);
}
if (![isolateUrl, flyUrl].every((value) => value.startsWith("https://"))) {
  console.error("Both endpoints must use HTTPS so the network path matches production.");
  process.exit(2);
}
if (!Number.isInteger(samples) || samples < 1 || !Number.isInteger(firstRequestTimeoutMs) || firstRequestTimeoutMs < 1 || concurrencies.some((n) => !Number.isInteger(n) || n < 1) || echoSizes.some((n) => !Number.isInteger(n) || n < 0) || !Number.isFinite(requestIntervalMs) || requestIntervalMs < 0) {
  console.error("SAMPLES, CONCURRENCY, and ECHO_SIZES must be valid positive integers; REQUEST_INTERVAL_MS must be non-negative.");
  process.exit(2);
}
if (modes.some((mode) => !["fresh", "warm"].includes(mode))) {
  console.error("MODES supports fresh and warm.");
  process.exit(2);
}

const endpoints = [
  { name: "isolate", base: new URL(isolateUrl) },
  { name: "fly", base: new URL(flyUrl) },
];
const digest = (body) => createHash("sha256").update(body).digest("hex");
const cases = [
  {
    name: "hello",
    method: "GET",
    path: "/hello?name=latency",
    expectedBodySha256: digest(Buffer.from("Hello, latency!\n")),
  },
  {
    name: "json",
    method: "POST",
    path: "/json",
    contentType: "application/json",
    body: Buffer.from('{"name":"latency"}'),
    expectedBodySha256: digest(Buffer.from('{"greeting":"Hello, latency!\\n"}')),
  },
  ...echoSizes.map((size) => ({
    name: `echo_${size}B`,
    method: "POST",
    path: "/echo",
    contentType: "application/octet-stream",
    body: Buffer.alloc(size, 0x61),
    expectedBodySha256: digest(Buffer.alloc(size, 0x61)),
  })),
];

const timestamp = new Date().toISOString().replaceAll(":", "-");
fs.mkdirSync(outputDir, { recursive: true });
const jsonlPath = path.join(outputDir, `${timestamp}.jsonl`);
const summaryPath = path.join(outputDir, `${timestamp}.summary.json`);
const rows = [];
const aggregates = [];

function parseList(value) {
  return value.split(",").map((part) => part.trim()).filter(Boolean);
}

function requestOnce(endpoint, testCase, mode, pairId, agent, { phase = "steady", timeoutMs = 30_000 } = {}) {
  return new Promise((resolve) => {
    const started = performance.now();
    const [pathname, query = ""] = testCase.path.split("?");
    const url = new URL(endpoint.base);
    url.pathname = `${url.pathname.replace(/\/+$/, "")}/${pathname.replace(/^\/+/, "")}`.replace(/\/{2,}/g, "/");
    url.search = query;
    url.searchParams.set("latency_run", pairId);
    const timings = { dns_ms: null, tcp_ms: null, tls_ms: null, ttfb_ms: null, total_ms: null };
    let bytes = 0;
    const bodyHash = createHash("sha256");
    let status = null;
    let finished = false;

    const finish = (error = null) => {
      if (finished) return;
      finished = true;
      timings.total_ms ??= performance.now() - started;
      const bodySha256 = bodyHash.digest("hex");
      resolve({
        timestamp: new Date().toISOString(),
        phase,
        pair_id: pairId,
        target: endpoint.name,
        case: testCase.name,
        mode,
        status,
        bytes,
        body_sha256: bodySha256,
        correct: status === 200 && bodySha256 === testCase.expectedBodySha256,
        reused_socket: Boolean(req.reusedSocket),
        ...timings,
        error: error ? String(error.message ?? error) : null,
      });
      if (mode === "fresh") agent?.destroy();
    };

    const req = https.request(url, {
      method: testCase.method,
      agent,
      headers: {
        "cache-control": "no-cache",
        connection: mode === "warm" ? "keep-alive" : "close",
        ...(testCase.contentType ? { "content-type": testCase.contentType } : {}),
        ...(testCase.body ? { "content-length": testCase.body.length } : {}),
      },
    }, (res) => {
      status = res.statusCode ?? null;
      timings.ttfb_ms = performance.now() - started;
      res.on("data", (chunk) => {
        bytes += chunk.length;
        bodyHash.update(chunk);
      });
      res.on("end", () => {
        timings.total_ms = performance.now() - started;
        finish();
      });
      res.on("error", finish);
    });

    req.on("socket", (socket) => {
      if (socket.connecting) {
        socket.once("lookup", () => { timings.dns_ms = performance.now() - started; });
        socket.once("connect", () => {
          timings.tcp_ms = performance.now() - started - (timings.dns_ms ?? 0);
        });
        socket.once("secureConnect", () => {
          timings.tls_ms = performance.now() - started - (timings.dns_ms ?? 0) - (timings.tcp_ms ?? 0);
        });
      }
    });
    req.on("error", finish);
    req.setTimeout(timeoutMs, () => req.destroy(new Error("request timed out")));
    if (testCase.body?.length) req.write(testCase.body);
    req.end();
  });
}

function percentile(sorted, p) {
  if (!sorted.length) return null;
  return sorted[Math.min(sorted.length - 1, Math.ceil(p * sorted.length) - 1)];
}

function summarize(items, elapsedMs) {
  const valid = items.filter((item) => item.correct && item.error === null);
  const total = valid.map((item) => item.total_ms).sort((a, b) => a - b);
  const ttfb = valid.map((item) => item.ttfb_ms).sort((a, b) => a - b);
  const average = (values) => values.length ? values.reduce((sum, value) => sum + value, 0) / values.length : null;
  const distribution = (values) => ({
    mean: average(values),
    p50: percentile(values, 0.50),
    p90: percentile(values, 0.90),
    p95: percentile(values, 0.95),
    p98: percentile(values, 0.98),
    p99: percentile(values, 0.99),
    max: values.length ? values.at(-1) : null,
  });
  const phase = (key) => {
    const values = valid.map((item) => item[key]).filter(Number.isFinite).sort((a, b) => a - b);
    return { p50: percentile(values, 0.50), p95: percentile(values, 0.95) };
  };
  return {
    requests: items.length,
    correct_responses: valid.length,
    errors: items.length - valid.length,
    error_rate: items.length ? (items.length - valid.length) / items.length : 0,
    successful_requests_per_second: elapsedMs > 0 ? valid.length / (elapsedMs / 1000) : null,
    total_ms: distribution(total),
    ttfb_ms: distribution(ttfb),
    phases_ms: { dns: phase("dns_ms"), tcp: phase("tcp_ms"), tls: phase("tls_ms") },
  };
}

let lastPairStarted = 0;
async function runPair(testCase, mode, concurrency, pairId, warmAgents) {
  const waitMs = requestIntervalMs - (performance.now() - lastPairStarted);
  if (waitMs > 0) await new Promise((resolve) => setTimeout(resolve, waitMs));
  lastPairStarted = performance.now();
  const agents = endpoints.map((endpoint) => mode === "warm"
    ? warmAgents.get(endpoint.name)
    : new https.Agent({ keepAlive: false, maxSockets: 1 }));
  return Promise.all(endpoints.map((endpoint, index) =>
    requestOnce(endpoint, testCase, mode, pairId, agents[index])));
}

async function measureFirstCorrect(endpoint, testCase) {
  const started = performance.now();
  let attempts = 0;
  let firstAttemptTtfbMs = null;
  while (performance.now() - started < firstRequestTimeoutMs) {
    attempts++;
    const row = await requestOnce(endpoint, testCase, "fresh", `first-${endpoint.name}-${attempts}`, new https.Agent({ keepAlive: false, maxSockets: 1 }), {
      phase: "first_correct",
      timeoutMs: Math.min(180_000, firstRequestTimeoutMs),
    });
    rows.push(row);
    fs.appendFileSync(jsonlPath, `${JSON.stringify(row)}\n`);
    if (attempts === 1) firstAttemptTtfbMs = row.ttfb_ms;
    if (row.correct) {
      return {
        target: endpoint.name,
        serviced_correctly: true,
        attempts,
        failed_attempts: attempts - 1,
        first_attempt_ttfb_ms: firstAttemptTtfbMs,
        until_correct_ms: performance.now() - started,
      };
    }
    if (row.status !== null && row.status < 500 && row.status !== 429) break;
    await new Promise((resolve) => setTimeout(resolve, 500));
  }
  return {
    target: endpoint.name,
    serviced_correctly: false,
    attempts,
    failed_attempts: attempts,
    first_attempt_ttfb_ms: firstAttemptTtfbMs,
    until_correct_ms: performance.now() - started,
  };
}

const warmAgents = new Map(endpoints.map(({ name }) => [name, new https.Agent({ keepAlive: true, maxSockets: Math.max(...concurrencies) })]));
let pairCounter = 0;
let failed = false;
const firstCorrectRequests = await Promise.all(endpoints.map((endpoint) =>
  measureFirstCorrect(endpoint, cases[0])));
if (firstCorrectRequests.some((result) => !result.serviced_correctly)) failed = true;
console.log(JSON.stringify({ phase: "first_correct", targets: firstCorrectRequests }));

// Wake both services before measurements: fresh mode means fresh HTTPS connections,
// not a provider-specific runtime or machine cold start.
for (let i = 0; i < 3; i++) {
  const [isolate, fly] = await runPair(cases[0], "warm", 1, `preflight-${i}`, warmAgents);
  const matched = isolate.correct && fly.correct && isolate.body_sha256 === fly.body_sha256;
  if (!matched) {
    console.error("Preflight failed: endpoints must both return matching HTTP 200 responses.");
    process.exit(1);
  }
}

for (const testCase of cases) {
  for (const mode of modes) {
    for (const concurrency of concurrencies) {
      if (mode === "warm") {
        for (let round = 0; round < 2; round++) {
          await Promise.all(Array.from({ length: concurrency }, (_, i) =>
            runPair(testCase, mode, concurrency, `warmup-${testCase.name}-${round}-${i}`, warmAgents)));
        }
      }
      const group = [];
      const groupStarted = performance.now();
      for (let offset = 0; offset < samples; offset += concurrency) {
        const batch = Array.from({ length: Math.min(concurrency, samples - offset) }, async () => {
          const pairId = `p${++pairCounter}`;
          const results = await runPair(testCase, mode, concurrency, pairId, warmAgents);
          rows.push(...results);
          group.push(...results);
          fs.appendFileSync(jsonlPath, `${results.map((row) => JSON.stringify(row)).join("\n")}\n`);
        });
        await Promise.all(batch);
      }
      const elapsedMs = performance.now() - groupStarted;
      const byTarget = Object.fromEntries(endpoints.map(({ name }) => [
        name,
        summarize(group.filter((row) => row.target === name), elapsedMs),
      ]));
      const isolateP50 = byTarget.isolate.total_ms.p50;
      const flyP50 = byTarget.fly.total_ms.p50;
      const paired = new Map();
      for (const row of group) {
        if (!paired.has(row.pair_id)) paired.set(row.pair_id, {});
        paired.get(row.pair_id)[row.target] = row;
      }
      const pairedResults = [...paired.values()];
      const matchingPairs = pairedResults.filter((pair) =>
        pair.isolate?.correct && pair.fly?.correct && pair.isolate?.error === null && pair.fly?.error === null &&
        pair.isolate.status >= 200 && pair.isolate.status < 300 &&
        pair.fly.status >= 200 && pair.fly.status < 300 &&
        pair.isolate.status === pair.fly.status && pair.isolate.body_sha256 === pair.fly.body_sha256);
      const responseMismatches = pairedResults.filter((pair) =>
        pair.isolate?.error === null && pair.fly?.error === null &&
        pair.isolate.status >= 200 && pair.isolate.status < 300 &&
        pair.fly.status >= 200 && pair.fly.status < 300 &&
        (pair.isolate.status !== pair.fly.status || pair.isolate.body_sha256 !== pair.fly.body_sha256)).length;
      const deltas = matchingPairs
        .map((pair) => pair.fly.total_ms - pair.isolate.total_ms)
        .sort((a, b) => a - b);
      const result = {
        case: testCase.name,
        mode,
        concurrency,
        samples,
        paired_samples: matchingPairs.length,
        response_mismatches: responseMismatches,
        targets: byTarget,
        paired_fly_minus_isolate_ms_p50: percentile(deltas, 0.5),
        fly_to_isolate_p50_ratio: isolateP50 && flyP50 ? flyP50 / isolateP50 : null,
      };
      aggregates.push(result);
      if (responseMismatches > 0 || byTarget.isolate.errors > 0 || byTarget.fly.errors > 0) failed = true;
      console.log(JSON.stringify(result));
    }
  }
}

for (const agent of warmAgents.values()) agent.destroy();
fs.writeFileSync(summaryPath, `${JSON.stringify({
  generated_at: new Date().toISOString(),
  client: { node: process.version, platform: process.platform, arch: process.arch },
  isolate_url: isolateUrl,
  fly_url: flyUrl,
  samples,
  first_request: firstCorrectRequests,
  first_request_timeout_ms: firstRequestTimeoutMs,
  concurrencies,
  modes,
  request_interval_ms: requestIntervalMs,
  cases: cases.map(({ name }) => name),
  raw_jsonl: path.basename(jsonlPath),
  raw_rows: rows.length,
  failed,
  aggregates,
}, null, 2)}\n`);
console.log(`Raw measurements: ${jsonlPath}`);
console.log(`Run metadata:     ${summaryPath}`);
if (failed) process.exitCode = 1;
