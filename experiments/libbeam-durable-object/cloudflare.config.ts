import { bindings, defineConfig, exports } from "cf/config";
import * as entrypoint from "./src/index.ts" with { type: "cf-worker" };

// An experiment (branch exp/libbeam-durable-object): one libbeam Isolate,
// compiled to wasm64, living in a Durable Object. Throwaway resources in
// lostera-individual-account only, served on a custom domain behind the
// account's "All domains in this account" Access application, with no
// workers.dev or preview URLs.
const NAME = "midgard-exp-libbeam-do";

export default defineConfig({
	accountId: "776b37f0f2474156eb01cf93c764b2e9",
	worker: {
		name: NAME,
		compatibilityDate: "2026-11-30",
		entrypoint,
		workersDev: false,
		previewUrls: false,
		domains: ["midgard-libbeam-do.lostera.me.cloudflare.dev"],
		observability: { enabled: true, logs: { enabled: true, invocationLogs: true } },
		env: {
			ISOLATES: bindings.durableObject({ worker: NAME, exportName: "BeamIsolate" }),
		},
		exports: {
			BeamIsolate: exports.durableObject({ storage: "sqlite" }),
		},
	},
});
