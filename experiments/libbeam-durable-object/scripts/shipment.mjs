// Encodes a packed artifact (manifest.json and modules/) as the shipment
// `midgard deploy` uploads, which the Durable Object loads.
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";

const [artifact, output] = process.argv.slice(2);
const manifestBytes = readFileSync(join(artifact, "manifest.json"));
const manifest = JSON.parse(manifestBytes);
const modules = manifest.modules.map(({ name, path }) => [Buffer.from(name), readFileSync(join(artifact, path))]);
const header = Buffer.alloc(6);
header.writeUInt32BE(manifestBytes.length, 0);
header.writeUInt16BE(modules.length, 4);
const parts = [Buffer.from("MIDGARD-SHIPMENT-1\n"), header, manifestBytes];
for (const [name, beam] of modules) {
	const sizes = Buffer.alloc(6);
	sizes.writeUInt16BE(name.length, 0);
	sizes.writeUInt32BE(beam.length, 2);
	parts.push(sizes, name, beam);
}
writeFileSync(output, Buffer.concat(parts));
console.log(`${output}: ${modules.length} modules, entry ${manifest.entrypoint.module}:${manifest.entrypoint.function}/1 (${manifest.entrypoint.protocol})`);
