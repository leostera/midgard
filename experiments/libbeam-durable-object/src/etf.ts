// External term format, for the terms native functions exchange with the
// Isolate: data only (libbeam RFD0005), as libbeam encodes and decodes them.
// Integers are numbers when safe and BigInts otherwise; floats are numbers;
// binaries are Uint8Arrays; lists are arrays.

export class Atom {
	constructor(readonly name: string) {}
}
export class Tuple {
	constructor(readonly elements: Term[]) {}
}
/** A float that happens to be whole, which a plain number would encode as an integer. */
export class Float {
	constructor(readonly value: number) {}
}
export type Term = number | bigint | Float | Atom | Tuple | Uint8Array | Term[] | Map<Term, Term>;

export const atom = (name: string) => new Atom(name);
export const tuple = (...elements: Term[]) => new Tuple(elements);

export class TermError extends Error {}

const VERSION = 131;
const utf8 = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true });
const latin1 = new TextDecoder("latin1");

export function decode(bytes: Uint8Array): Term {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	let at = 0;
	const need = (n: number) => {
		if (at + n > bytes.length) throw new TermError("truncated term");
	};
	const u8 = () => (need(1), bytes[at++]);
	const u16 = () => (need(2), (at += 2), view.getUint16(at - 2));
	const u32 = () => (need(4), (at += 4), view.getUint32(at - 4));
	const take = (n: number) => (need(n), bytes.subarray(at, (at += n)));
	const term = (): Term => {
		const tag = u8();
		switch (tag) {
			case 97:
				return u8();
			case 98:
				return (need(4), (at += 4), view.getInt32(at - 4));
			case 110:
			case 111: {
				const size = tag === 110 ? u8() : u32();
				const negative = u8() !== 0;
				let value = 0n;
				const digits = take(size);
				for (let i = size - 1; i >= 0; i--) value = (value << 8n) | BigInt(digits[i]);
				if (negative) value = -value;
				return Number.isSafeInteger(Number(value)) ? Number(value) : value;
			}
			case 70:
				return (need(8), (at += 8), view.getFloat64(at - 8));
			case 118:
				return new Atom(utf8.decode(take(u16())));
			case 119:
				return new Atom(utf8.decode(take(u8())));
			case 100:
				return new Atom(latin1.decode(take(u16())));
			case 115:
				return new Atom(latin1.decode(take(u8())));
			case 104:
			case 105: {
				const arity = tag === 104 ? u8() : u32();
				const elements: Term[] = [];
				for (let i = 0; i < arity; i++) elements.push(term());
				return new Tuple(elements);
			}
			case 106:
				return [];
			case 107:
				return [...take(u16())];
			case 108: {
				const count = u32();
				const elements: Term[] = [];
				for (let i = 0; i < count; i++) elements.push(term());
				const tail = term();
				if (!Array.isArray(tail) || tail.length) throw new TermError("improper list");
				return elements;
			}
			case 109:
				return take(u32()).slice();
			case 116: {
				const size = u32();
				const map = new Map<Term, Term>();
				for (let i = 0; i < size; i++) {
					const key = term();
					map.set(key, term());
				}
				return map;
			}
			default:
				throw new TermError(`unsupported term tag ${tag}`);
		}
	};
	if (u8() !== VERSION) throw new TermError("not external term format");
	const value = term();
	if (at !== bytes.length) throw new TermError("bytes after the term");
	return value;
}

export function encode(value: Term): Uint8Array {
	const out: number[] = [VERSION];
	const u32 = (n: number) => out.push(n >>> 24, (n >>> 16) & 255, (n >>> 8) & 255, n & 255);
	const bytes = (b: Uint8Array) => {
		for (const byte of b) out.push(byte);
	};
	const integer = (n: bigint) => {
		if (n >= 0n && n <= 255n) return out.push(97, Number(n));
		if (n >= -(2n ** 31n) && n < 2n ** 31n) {
			out.push(98);
			return u32(Number(BigInt.asUintN(32, n)));
		}
		const digits: number[] = [];
		for (let magnitude = n < 0n ? -n : n; magnitude > 0n; magnitude >>= 8n) digits.push(Number(magnitude & 255n));
		out.push(110, digits.length, n < 0n ? 1 : 0, ...digits);
	};
	const float = (n: number) => {
		const buffer = new DataView(new ArrayBuffer(8));
		buffer.setFloat64(0, n);
		out.push(70);
		bytes(new Uint8Array(buffer.buffer));
	};
	const term = (t: Term): void => {
		if (typeof t === "bigint") return void integer(t);
		if (typeof t === "number") return Number.isInteger(t) ? void integer(BigInt(t)) : float(t);
		if (t instanceof Float) return float(t.value);
		if (t instanceof Atom) {
			const name = new TextEncoder().encode(t.name);
			if (name.length > 255) throw new TermError("atom too long");
			out.push(119, name.length);
			return bytes(name);
		}
		if (t instanceof Tuple) {
			if (t.elements.length <= 255) out.push(104, t.elements.length);
			else (out.push(105), u32(t.elements.length));
			return t.elements.forEach(term);
		}
		if (t instanceof Uint8Array) {
			out.push(109);
			u32(t.length);
			return bytes(t);
		}
		if (Array.isArray(t)) {
			if (t.length) {
				out.push(108);
				u32(t.length);
				t.forEach(term);
			}
			return void out.push(106);
		}
		if (t instanceof Map) {
			out.push(116);
			u32(t.size);
			for (const [key, item] of t) (term(key), term(item));
			return;
		}
		throw new TermError("not a term");
	};
	term(value);
	return Uint8Array.from(out);
}

/** A term's text, for an iodata argument: a binary, or a list of binaries, bytes and lists. */
export function iodata(t: Term): Uint8Array {
	if (t instanceof Uint8Array) return t;
	if (!Array.isArray(t)) throw new TermError("not iodata");
	const parts: Uint8Array[] = [];
	const walk = (item: Term) => {
		if (item instanceof Uint8Array) parts.push(item);
		else if (typeof item === "number" && Number.isInteger(item) && item >= 0 && item <= 255) parts.push(Uint8Array.of(item));
		else if (Array.isArray(item)) item.forEach(walk);
		else throw new TermError("not iodata");
	};
	walk(t);
	const joined = new Uint8Array(parts.reduce((size, part) => size + part.length, 0));
	let at = 0;
	for (const part of parts) (joined.set(part, at), (at += part.length));
	return joined;
}
