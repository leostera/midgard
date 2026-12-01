// Sends the example worker's requests to a running deployment (cf dev by
// default) and checks the answers. Usage: node scripts/check.mjs [BASE_URL]
// CF_ACCESS_TOKEN, when set, goes along for Cloudflare Access.
const base = process.argv[2] ?? "http://localhost:8791";
const access = process.env.CF_ACCESS_TOKEN;
const fetch = (url, init = {}) =>
	globalThis.fetch(url, { ...init, headers: { ...init.headers, ...(access ? { "cf-access-token": access } : {}) } });
const checks = [
	["GET", "/", 200, "Hello Joe!"],
	["GET", "/hello", 200, "hello, world!"],
	["GET", "/hello/joe", 200, "hello, joe!"],
	["GET", "/nope", 404, "Not found\n"],
	["POST", "/hello/joe", 404, "Not found\n"],
	["GET", "/sleep/50", 200, "slept 50 ms"],
	["GET", "/later", 200, "done after 20 ms"],
	["GET", "/relay", 200, "10 then 30"],
];
let failed = 0;
for (const [method, path, status, body] of checks) {
	const started = performance.now();
	const response = await fetch(base + path, { method, body: method === "POST" ? "hi" : undefined });
	const text = await response.text();
	const ms = Math.round(performance.now() - started);
	const ok = response.status === status && text === body;
	failed += ok ? 0 : 1;
	console.log(`${ok ? "ok  " : "FAIL"} ${method} ${path} -> ${response.status} ${JSON.stringify(text)} in ${ms} ms (calls ${response.headers.get("x-libbeam-calls")})`);
}
const big = await fetch(base + "/", { method: "POST", body: new Uint8Array(40_000) });
failed += big.status === 413 ? 0 : 1;
console.log(`${big.status === 413 ? "ok  " : "FAIL"} POST / with 40 kB -> ${big.status}`);
// Calls run side by side in the Isolate: a sleeping one holds up no other,
// and one waiting on a message gets 504 at midgard's 10 s deadline.
const late = "the worker failed (11): the call didn't answer within 10000 ms\n";
const together = [
	["/sleep/200", 200, "slept 200 ms", 200],
	["/sleep/300", 200, "slept 300 ms", 300],
	["/hello", 200, "hello, world!", 0],
	["/forever", 504, late, 10_000],
	["/sleep/20000", 504, late, 10_000],
];
const started = performance.now();
await Promise.all(together.map(async ([path, status, body, ms]) => {
	const response = await fetch(base + path);
	const text = await response.text();
	const took = Math.round(performance.now() - started);
	const ok = response.status === status && text === body && took >= ms && took < ms + 250;
	failed += ok ? 0 : 1;
	console.log(`${ok ? "ok  " : "FAIL"} together: GET ${path} -> ${response.status} ${JSON.stringify(text)} at ${took} ms (want ~${ms})`);
}));
// Two requests meet in the Isolate: one waits under a name, another speaks.
const waiting = fetch(base + "/wait/joe").then(async (response) => [response.status, await response.text()]);
// /wait may not have registered yet: speak until someone listens.
let said, saidText;
for (let attempt = 0; attempt < 50; attempt++) {
	said = await fetch(base + "/say/joe/hej");
	saidText = await said.text();
	if (said.status !== 404) break;
}
const [heardStatus, heardText] = await waiting;
const met = said.status === 200 && saidText === "said: hej" && heardStatus === 200 && heardText === "heard: hej";
failed += met ? 0 : 1;
console.log(`${met ? "ok  " : "FAIL"} meet: /say/joe/hej -> ${said.status} ${JSON.stringify(saidText)}; /wait/joe -> ${heardStatus} ${JSON.stringify(heardText)}`);
const nobody = await fetch(base + "/say/ana/hi");
const nobodyText = await nobody.text();
failed += nobody.status === 404 ? 0 : 1;
console.log(`${nobody.status === 404 ? "ok  " : "FAIL"} meet: /say/ana/hi -> ${nobody.status} ${JSON.stringify(nobodyText)}`);
// The Durable Object's SQLite database, from Erlang (midgard_sqlite).
const sqlChecks = [
	["GET", "/sql/values", undefined, 200, /^values round-trip$/],
	["GET", "/sql/pid", undefined, 200, /^badarg$/],
	["GET", "/sql/rollback", undefined, 200, /^rolled back; .*syntax error/],
];
for (const [method, path, body, status, pattern] of sqlChecks) {
	const response = await fetch(base + path, { method, body });
	const text = await response.text();
	const ok = response.status === status && pattern.test(text);
	failed += ok ? 0 : 1;
	console.log(`${ok ? "ok  " : "FAIL"} sqlite: ${method} ${path} -> ${response.status} ${JSON.stringify(text)}`);
}
const visit = async () => Number((await (await fetch(base + "/visits")).text()).replace("visit ", ""));
const [first, second] = [await visit(), await visit()];
const counted = Number.isInteger(first) && second === first + 1;
failed += counted ? 0 : 1;
console.log(`${counted ? "ok  " : "FAIL"} sqlite: /visits counts ${first} then ${second}`);
const note = `note from check at ${new Date().toISOString()}`;
const saved = await fetch(base + "/notes", { method: "POST", body: note });
const savedText = await saved.text();
const id = savedText.match(/^note (\d+)\n$/)?.[1];
const listed = await (await fetch(base + "/notes")).text();
const kept = saved.status === 201 && id && listed.includes(`${id}: ${note}\n`);
failed += kept ? 0 : 1;
console.log(`${kept ? "ok  " : "FAIL"} sqlite: POST /notes -> ${saved.status} ${JSON.stringify(savedText)}; GET /notes lists it`);
process.exit(failed ? 1 : 0);
