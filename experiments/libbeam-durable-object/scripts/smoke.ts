// Runs the wasm Isolate in Node, as the Durable Object does: boot the
// shipment, then GET each path. Usage: node scripts/smoke.ts PATH...
// SHIPMENT and MEMORY_MIB override the bundled shipment and the 64 MiB limit.
import { readFileSync } from "node:fs";
import { decodeResponse, encodeRequest } from "../src/frames.ts";
import { Isolate } from "../src/isolate.ts";
import { entryOf } from "../src/shipment.ts";

const root = new URL("../src/generated/", import.meta.url);
const isolate = await Isolate.create(new WebAssembly.Module(readFileSync(new URL("libbeam.wasm", root))));
const shipment = new Uint8Array(readFileSync(process.env.SHIPMENT ?? new URL("worker.bin", root)));
const entry = entryOf(shipment);
let started = performance.now();
isolate.boot(shipment, { memoryBytes: Number(process.env.MEMORY_MIB ?? 64) << 20, workUnits: 10_000_000 });
console.log(`booted ${entry.module} in ${Math.round(performance.now() - started)} ms`);
for (const path of process.argv.slice(2)) {
	const frame = encodeRequest({ method: "GET", path, query: "", headers: [], body: new Uint8Array() });
	started = performance.now();
	try {
		const response = decodeResponse(await isolate.call(entry.module, entry.function, frame, 2_000));
		console.log(`GET ${path} -> ${response?.status} ${JSON.stringify(new TextDecoder().decode(response?.body))} in ${Math.round(performance.now() - started)} ms`);
	} catch (error) {
		console.log(`GET ${path} -> failed in ${Math.round(performance.now() - started)} ms: ${error.message}`);
	}
}
console.log("isolate memory", isolate.memory(), "instance bytes", isolate.instanceBytes());
// Side by side: sleeps overlap, and nothing waits behind them.
started = performance.now();
const paths = ["/sleep/200", "/sleep/300", "/hello", "/relay"];
const answers = await Promise.all(paths.map(async (path) => {
	const frame = encodeRequest({ method: "GET", path, query: "", headers: [], body: new Uint8Array() });
	const response = decodeResponse(await isolate.call(entry.module, entry.function, frame, 2_000));
	return `${path} ${response?.status} at ${Math.round(performance.now() - started)} ms`;
}));
console.log(`together: ${answers.join(", ")}`);
process.exit(0);
