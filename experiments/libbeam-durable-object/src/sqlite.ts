// midgard_sqlite (packages/erlang/src/midgard_sqlite.erl) on a Durable
// Object's SQLite storage, as midgard RFD0012 describes it. The Isolate calls
// these synchronously, in the middle of its turn, so Cloudflare's rules for
// writes without an await between them hold: they commit together, and no
// response leaves before they are durable.
import { Atom, Float, type Term, TermError, Tuple, atom, decode, encode, iodata, tuple } from "./etf.ts";

/** A native function's answer: a term to return, or to raise as an error. */
export type NativeAnswer = { raised: boolean; term: Uint8Array };
/** The host's native functions, by name/arity, with their ETF argument list. */
export type Natives = (name: string, args: Uint8Array) => NativeAnswer;

/** An argument SQLite can't take: the caller raises badarg. */
class BadArg extends Error {}

const strict = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true });
const encoder = new TextEncoder();

export function sqlite(storage: DurableObjectStorage): Natives {
	return (name, bytes) => {
		try {
			const args = decode(bytes);
			if (!Array.isArray(args)) throw new BadArg();
			return { raised: false, term: encode(call(storage, name, args)) };
		} catch (error) {
			if (error instanceof BadArg || error instanceof TermError) return { raised: true, term: encode(atom("badarg")) };
			throw error;
		}
	};
}

function call(storage: DurableObjectStorage, name: string, args: Term[]): Term {
	switch (name) {
		case "query/2":
		case "query/3": {
			const [statement, params, options] = args;
			const columns = name === "query/3" && wantsColumns(options);
			const sql = textOf(statement);
			return attempt(() => {
				const { names, rows } = run(storage.sql, sql, params);
				return columns ? tuple(names.map((column) => encoder.encode(column)), rows) : rows;
			});
		}
		case "transaction/1": {
			const [statements] = args;
			if (!Array.isArray(statements)) throw new BadArg();
			const parsed = statements.map((statement) => {
				if (!(statement instanceof Tuple) || statement.elements.length !== 2) throw new BadArg();
				return [textOf(statement.elements[0]), statement.elements[1]] as const;
			});
			// A throw inside rolls every statement back, a BadArg included.
			return attempt(() => storage.transactionSync(() => parsed.map(([sql, params]) => run(storage.sql, sql, params).rows)));
		}
		default:
			throw new BadArg();
	}
}

/** {ok, Value}, or {error, {sql, Message}} when SQLite refuses the statement. */
function attempt(work: () => Term): Term {
	try {
		return tuple(atom("ok"), work());
	} catch (error) {
		if (error instanceof BadArg || error instanceof TermError) throw error;
		const message = error instanceof Error ? error.message : String(error);
		return tuple(atom("error"), tuple(atom("sql"), encoder.encode(message)));
	}
}

function run(sql: SqlStorage, statement: string, params: Term): { names: string[]; rows: Term[] } {
	if (!Array.isArray(params)) throw new BadArg();
	const cursor = sql.exec(statement, ...params.map(bind));
	const rows = [...cursor.raw()].map((row) => row.map(valueOf));
	return { names: cursor.columnNames, rows };
}

/** An Erlang value as a SQLite parameter; see midgard_sqlite's table. */
function bind(value: Term): SqlStorageValue {
	if (typeof value === "number") return value;
	if (value instanceof Uint8Array) return textOf(value);
	if (value instanceof Tuple && value.elements.length === 2) {
		const [tag, blob] = value.elements;
		if (tag instanceof Atom && tag.name === "blob" && blob instanceof Uint8Array) return blob.slice().buffer;
	}
	if (value instanceof Atom) {
		if (value.name === "null") return null;
		if (value.name === "true") return 1;
		if (value.name === "false") return 0;
	}
	// BigInts are integers beyond what a JavaScript number carries exactly.
	throw new BadArg();
}

function valueOf(value: SqlStorageValue): Term {
	if (value === null) return atom("null");
	if (typeof value === "number") return Number.isInteger(value) ? value : new Float(value);
	if (typeof value === "string") return encoder.encode(value);
	if (value instanceof ArrayBuffer) return new Uint8Array(value);
	throw new TermError(`SQLite returned a ${typeof value}`);
}

function textOf(term: Term | undefined): string {
	try {
		return strict.decode(iodata(term ?? []));
	} catch {
		throw new BadArg();
	}
}

function wantsColumns(options: Term | undefined): boolean {
	if (!(options instanceof Map)) throw new BadArg();
	for (const [key, value] of options) {
		if (key instanceof Atom && key.name === "columns") return value instanceof Atom && value.name === "true";
	}
	return false;
}
