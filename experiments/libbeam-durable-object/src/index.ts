// One libbeam Isolate in a Durable Object. The Worker turns each HTTP
// request into a midgard.bytes.v1 frame and hands it to the Durable Object
// named after the worker it serves; the Durable Object keeps the Isolate in
// memory between requests, booting it from the bundled shipment when it
// starts (or restarts after eviction).
import { DurableObject, env } from "cloudflare:workers";
import libbeam from "./generated/libbeam.wasm";
import shipment from "./generated/worker.bin";
import { decodeResponse, encodeRequest, FrameError, LIMITS } from "./frames.ts";
import { Isolate, IsolateError, TIMEOUT } from "./isolate.ts";
import { entryOf } from "./shipment.ts";
import { sqlite } from "./sqlite.ts";

/** The worker the bundled shipment carries, and the entry it names. */
const SHIPMENT = new Uint8Array(shipment);
const ENTRY = entryOf(SHIPMENT);
const LIMITS_PER_ISOLATE = { memoryBytes: 64 << 20, workUnits: 10_000_000 };
/** midgard's default request timeout (runtime/crates/midgard/src/config.rs). */
const REQUEST_TIMEOUT_MS = 10_000;

type Stats = { calls: number; memory: { current: number; peak: number }; instanceBytes: number };
/** What one call came to. A failure is a value: RPC keeps an error's message, not its code. */
type Answer = ({ answered: true; frame: Uint8Array } | { answered: false; code: number; message: string }) & Stats;

export class BeamIsolate extends DurableObject<Env> {
	#isolate!: Isolate;
	#calls = 0;

	constructor(ctx: DurableObjectState, env: Env) {
		super(ctx, env);
		ctx.blockConcurrencyWhile(async () => {
			this.#isolate = await Isolate.create(libbeam, sqlite(ctx.storage));
			this.#isolate.boot(SHIPMENT, LIMITS_PER_ISOLATE);
		});
	}

	/** Runs one request frame through the Isolate, alongside any others. */
	async handle(frame: Uint8Array): Promise<Answer> {
		this.#calls += 1;
		const calls = this.#calls;
		try {
			const answer = await this.#isolate.call(ENTRY.module, ENTRY.function, frame, REQUEST_TIMEOUT_MS);
			return { answered: true, frame: answer, ...this.#stats(calls) };
		} catch (error) {
			if (!(error instanceof IsolateError)) throw error;
			return { answered: false, code: error.code, message: error.message, ...this.#stats(calls) };
		}
	}

	#stats(calls: number): Stats {
		return { calls, memory: this.#isolate.memory(), instanceBytes: this.#isolate.instanceBytes() };
	}
}

// What Cloudflare and Access add on the way in. The worker inside sees the
// request its client made, and the frame keeps its 8 KiB of headers for it.
const EDGE_HEADERS = /^(cf-|cdn-loop$|x-forwarded-|x-real-ip$)/;

async function frameOf(request: Request): Promise<Uint8Array> {
	const url = new URL(request.url);
	const headers: [string, Uint8Array][] = [];
	const encoder = new TextEncoder();
	for (const [name, value] of request.headers) {
		if (EDGE_HEADERS.test(name)) continue;
		const kept = name === "cookie" ? withoutAccessCookie(value) : value;
		if (kept) headers.push([name, encoder.encode(kept)]);
	}
	const body = request.body ? await bounded(request.body, LIMITS.body) : new Uint8Array();
	return encodeRequest({ method: request.method, path: url.pathname, query: url.search.slice(1), headers, body });
}

function withoutAccessCookie(cookie: string): string {
	return cookie
		.split(";")
		.map((part) => part.trim())
		.filter((part) => part && !part.startsWith("CF_Authorization="))
		.join("; ");
}

/** The body, refusing it as soon as it is longer than limit. */
async function bounded(stream: ReadableStream<Uint8Array>, limit: number): Promise<Uint8Array> {
	const chunks: Uint8Array[] = [];
	let size = 0;
	for await (const chunk of stream) {
		size += chunk.length;
		if (size > limit) throw new FrameError(413, "the body must be at most 32 KiB");
		chunks.push(chunk);
	}
	const body = new Uint8Array(size);
	let at = 0;
	for (const chunk of chunks) {
		body.set(chunk, at);
		at += chunk.length;
	}
	return body;
}

function plain(status: number, text: string): Response {
	return new Response(`${text}\n`, { status, headers: { "content-type": "text/plain; charset=utf-8" } });
}

export default { fetch: serve } satisfies ExportedHandler<Env>;

async function serve(request: Request): Promise<Response> {
	let frame: Uint8Array;
	try {
		frame = await frameOf(request);
	} catch (error) {
		if (error instanceof FrameError) return plain(error.status, error.message);
		throw error;
	}
	// The generated Env can't see BeamIsolate: cloudflare.config.ts imports
	// this module, so its type is cut where the two refer to each other.
	const isolates = env.ISOLATES as DurableObjectNamespace<BeamIsolate>;
	const answer = await isolates.getByName(ENTRY.module).handle(frame);
	if (!answer.answered) {
		return plain(answer.code === TIMEOUT ? 504 : 502, `the worker failed (${answer.code}): ${answer.message}`);
	}
	const response = decodeResponse(answer.frame);
	if (!response) return plain(502, "the worker returned a malformed response frame");
	return new Response(response.body, {
		status: response.status,
		headers: {
			"content-type": "text/plain; charset=utf-8",
			"x-libbeam-calls": String(answer.calls),
			"x-libbeam-isolate-bytes": `${answer.memory.current}; peak=${answer.memory.peak}`,
			"x-libbeam-instance-bytes": String(answer.instanceBytes),
		},
	});
}
