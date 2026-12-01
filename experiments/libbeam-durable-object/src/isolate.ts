// The libbeam Isolate inside one WebAssembly instance (native/isolate.c):
// boot it from a midgard shipment, then call it with bytes. libbeam is built
// for wasm64, so pointers and sizes cross into JavaScript as BigInts.
import createLibbeam, { type MainModule } from "./generated/libbeam.mjs";
import type { Natives } from "./sqlite.ts";

/** A libbeam error: its libbeam_error_code and message. */
export class IsolateError extends Error {
	code: number;
	constructor(code: number, message: string) {
		super(message);
		this.code = code;
	}
}

export const TIMEOUT = 11; // LIBBEAM_ERROR_TIMEOUT
const PENDING = 1000; // native/isolate.c: nothing can run until time passes or the host acts
const NO_TIMER = 0xffff_ffff_ffff_ffffn;

export type Limits = { memoryBytes: number; workUnits: number };

type Pending = {
	call: bigint;
	deadline: number;
	timeoutMs: number;
	resolve: (answer: Uint8Array) => void;
	reject: (error: IsolateError) => void;
};

export class Isolate {
	#wasm: MainModule;
	#natives: Natives | undefined;
	#calls = new Set<Pending>();
	#timer: ReturnType<typeof setTimeout> | undefined;

	private constructor(wasm: MainModule, natives: Natives | undefined) {
		this.#wasm = wasm;
		this.#natives = natives;
	}

	/**
	 * Instantiates libbeam from its compiled module, as Workers import it.
	 * natives answers the Isolate's native calls (midgard_sqlite); without
	 * it, they raise native_error.
	 */
	static async create(module: WebAssembly.Module, natives?: Natives): Promise<Isolate> {
		let isolate: Isolate | undefined;
		const options = {
			instantiateWasm(imports: WebAssembly.Imports, done: (instance: WebAssembly.Instance, module: WebAssembly.Module) => void) {
				const instance = new WebAssembly.Instance(module, imports);
				done(instance, module);
				return instance.exports;
			},
			// native/isolate.c's md_native calls this, inside a wait.
			nativeCall: (name: string, args: number, size: number) => {
				if (isolate) isolate.#native(name, args, size);
			},
		};
		const wasm = await createLibbeam(options as Parameters<typeof createLibbeam>[0]);
		isolate = new Isolate(wasm, natives);
		return isolate;
	}

	/**
	 * Answers one native call, synchronously, through md_answer. An exception
	 * must not unwind through libbeam: the call goes unanswered instead, and
	 * its caller raises native_error.
	 */
	#native(name: string, args: number, size: number): void {
		if (!this.#natives) return;
		try {
			const answer = this.#natives(name, this.#wasm.HEAPU8.slice(args, args + size));
			const pointer = this.#copyIn(answer.term);
			this.#wasm._md_answer(pointer, BigInt(answer.term.length), answer.raised ? 1 : 0);
		} catch (error) {
			console.error(JSON.stringify({ message: "native call failed", name, error: String(error) }));
		}
	}

	boot(shipment: Uint8Array, { memoryBytes, workUnits }: Limits): void {
		const pointer = this.#copyIn(shipment);
		try {
			this.#check(this.#wasm._md_boot(pointer, BigInt(shipment.length), BigInt(memoryBytes), BigInt(workUnits)));
		} finally {
			this.#wasm._md_free(pointer);
		}
	}

	/**
	 * Calls module:fun/1 with input; resolves to the binary it returns. Calls
	 * run side by side, as processes in the Isolate. Time doesn't pass while a
	 * Worker runs code, so while every call waits (on a timer, or a message
	 * another call may send), the Isolate steps out to the event loop until
	 * the next timer or call deadline. A call fails with TIMEOUT after
	 * timeoutMs, as midgard's do.
	 */
	call(module: string, fun: string, input: Uint8Array, timeoutMs: number): Promise<Uint8Array> {
		const encoder = new TextEncoder();
		const [moduleBytes, funBytes] = [encoder.encode(module), encoder.encode(fun)];
		const pointers = [this.#copyIn(moduleBytes), this.#copyIn(funBytes), this.#copyIn(input)];
		let call: bigint;
		try {
			const [m, f, i] = pointers;
			call = this.#wasm._md_call(m, BigInt(moduleBytes.length), f, BigInt(funBytes.length), i, BigInt(input.length)) as bigint;
		} finally {
			for (const pointer of pointers) this.#wasm._md_free(pointer);
		}
		if (!call) return Promise.reject(this.#error(this.#wasm._md_code()));
		return new Promise((resolve, reject) => {
			this.#calls.add({ call, deadline: Date.now() + timeoutMs, timeoutMs, resolve, reject });
			this.#sweep();
		});
	}

	/**
	 * Runs the Isolate and settles every call it can. A wait runs every
	 * process, but stops once its own call settles, which can unblock calls
	 * already passed over: sweep again until a pass settles none.
	 */
	#sweep(): void {
		let settled = true;
		while (settled) {
			settled = false;
			const now = Date.now();
			for (const pending of this.#calls) {
				const code = this.#wasm._md_wait(pending.call);
				if (code === PENDING && now < pending.deadline) continue;
				this.#calls.delete(pending);
				settled = true;
				if (code === 0) pending.resolve(this.#result(pending.call));
				else if (code === PENDING) pending.reject(this.#cancel(pending));
				else pending.reject(this.#error(code));
				this.#wasm._md_release(pending.call);
			}
		}
		this.#schedule();
	}

	/** Sweeps again at the next timer or call deadline, whichever comes first. */
	#schedule(): void {
		if (this.#timer !== undefined) clearTimeout(this.#timer);
		this.#timer = undefined;
		if (!this.#calls.size) return;
		let at = Math.min(...[...this.#calls].map((pending) => pending.deadline));
		// An i64 crosses as a signed BigInt: UINT64_MAX would read as -1n.
		const next = BigInt.asUintN(64, this.#wasm._md_next_timer() as bigint);
		if (next !== NO_TIMER) at = Math.min(at, Date.now() + Math.ceil(Number(next) / 1e6));
		this.#timer = setTimeout(() => this.#sweep(), Math.max(0, at - Date.now()));
	}

	#result(call: bigint): Uint8Array {
		const result = Number(this.#wasm._md_result(call));
		return this.#wasm.HEAPU8.slice(result, result + Number(this.#wasm._md_result_size(call)));
	}

	#cancel({ call, timeoutMs }: Pending): IsolateError {
		const why = `the call didn't answer within ${timeoutMs} ms`;
		const reason = this.#copyIn(new TextEncoder().encode(`${why}\0`));
		try {
			this.#wasm._md_cancel(call, reason);
		} finally {
			this.#wasm._md_free(reason);
		}
		return new IsolateError(TIMEOUT, why);
	}

	/** Calls waiting to settle. */
	inFlight(): number {
		return this.#calls.size;
	}

	/** Bytes the Isolate holds now, and the most it has held. */
	memory(): { current: number; peak: number } {
		return { current: Number(this.#wasm._md_memory(0)), peak: Number(this.#wasm._md_memory(1)) };
	}

	/** The WebAssembly memory the whole instance has, libbeam's heap included. */
	instanceBytes(): number {
		return this.#wasm.HEAPU8.length;
	}

	#copyIn(bytes: Uint8Array): bigint {
		const pointer = this.#wasm._md_alloc(BigInt(bytes.length)) as bigint;
		if (!pointer) throw new IsolateError(0, "out of WebAssembly memory");
		this.#wasm.HEAPU8.set(bytes, Number(pointer));
		return pointer;
	}

	#check(code: number): void {
		if (code) throw this.#error(code);
	}

	#error(code: number): IsolateError {
		return new IsolateError(code, this.#wasm.UTF8ToString(Number(this.#wasm._md_error())));
	}
}
