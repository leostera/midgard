// midgard.bytes.v1 (RFD0002) frames, as runtime/crates/midgard/src/protocol.rs
// encodes requests and decodes responses, with the same limits:
//
//   request:  <<1, method:8, path:16, query:16, headers:8, body:16,
//               method, path, query, [<<name:8, value:16, name, value>>], body>>
//   response: <<2, status:16, size:16, body:size>>

export const LIMITS = {
	method: 16,
	path: 2048,
	query: 2048,
	body: 32_768,
	headers: 32,
	headerBytes: 8192,
	headerName: 128,
	headerValue: 4096,
};

/** A request the frame can't carry, with the HTTP status that says why. */
export class FrameError extends Error {
	status: number;
	constructor(status: number, message: string) {
		super(message);
		this.status = status;
	}
}

export type FrameRequest = {
	method: string;
	path: string;
	query: string;
	headers: [string, Uint8Array][];
	body: Uint8Array;
};

const encoder = new TextEncoder();

export function encodeRequest({ method, path, query, headers, body }: FrameRequest): Uint8Array {
	if (!/^[A-Z]{1,16}$/.test(method)) throw new FrameError(405, "the method must be 1-16 uppercase letters");
	const pathBytes = encoder.encode(path);
	const queryBytes = encoder.encode(query);
	if (!path.startsWith("/") || pathBytes.length > LIMITS.path) throw new FrameError(414, "the path must be at most 2048 bytes");
	if (queryBytes.length > LIMITS.query) throw new FrameError(414, "the query string must be at most 2048 bytes");
	if (body.length > LIMITS.body) throw new FrameError(413, "the body must be at most 32 KiB");
	if (headers.length > LIMITS.headers) throw new FrameError(431, "at most 32 headers");
	let headerBytes = 0;
	const encoded: [Uint8Array, Uint8Array][] = [];
	for (const [name, value] of headers) {
		if (!/^[a-z0-9-]{1,128}$/.test(name)) throw new FrameError(400, `header ${name} has a name outside a-z, 0-9 and -`);
		if (value.length > LIMITS.headerValue || value.includes(13) || value.includes(10)) {
			throw new FrameError(431, `header ${name} has a value over 4096 bytes or with CR/LF`);
		}
		headerBytes += name.length + value.length + 3;
		if (headerBytes > LIMITS.headerBytes) throw new FrameError(431, "headers must total at most 8192 bytes");
		encoded.push([encoder.encode(name), value]);
	}
	const frame = new Uint8Array(9 + method.length + pathBytes.length + queryBytes.length + headerBytes + body.length);
	const view = new DataView(frame.buffer);
	frame[0] = 1;
	frame[1] = method.length;
	view.setUint16(2, pathBytes.length);
	view.setUint16(4, queryBytes.length);
	frame[6] = encoded.length;
	view.setUint16(7, body.length);
	let at = 9;
	const put = (bytes: Uint8Array) => {
		frame.set(bytes, at);
		at += bytes.length;
	};
	put(encoder.encode(method));
	put(pathBytes);
	put(queryBytes);
	for (const [name, value] of encoded) {
		frame[at] = name.length;
		view.setUint16(at + 1, value.length);
		at += 3;
		put(name);
		put(value);
	}
	put(body);
	return frame;
}

/** A response frame's status (100-599) and body, or null when it is malformed. */
export function decodeResponse(frame: Uint8Array): { status: number; body: Uint8Array } | null {
	if (frame.length < 5 || frame[0] !== 2) return null;
	const view = new DataView(frame.buffer, frame.byteOffset, frame.byteLength);
	const status = view.getUint16(1);
	const size = view.getUint16(3);
	if (status < 100 || status > 599 || frame.length !== 5 + size) return null;
	return { status, body: frame.subarray(5) };
}
