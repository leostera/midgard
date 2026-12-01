// The manifest at the head of a midgard shipment (what `midgard deploy`
// uploads): "MIDGARD-SHIPMENT-1\n", manifest size (u32), module count (u16),
// then the manifest JSON. Only the entrypoint matters here.
export type Entry = { module: string; function: string; protocol: string };

const MAGIC = "MIDGARD-SHIPMENT-1\n";

export function entryOf(shipment: Uint8Array): Entry {
	const decoder = new TextDecoder();
	if (decoder.decode(shipment.subarray(0, MAGIC.length)) !== MAGIC) throw new Error("not a midgard shipment");
	const view = new DataView(shipment.buffer, shipment.byteOffset, shipment.byteLength);
	const size = view.getUint32(MAGIC.length);
	const start = MAGIC.length + 6;
	const { entrypoint } = JSON.parse(decoder.decode(shipment.subarray(start, start + size)));
	if (entrypoint?.protocol !== "midgard.bytes.v1") throw new Error(`unsupported protocol ${entrypoint?.protocol}`);
	return entrypoint;
}
