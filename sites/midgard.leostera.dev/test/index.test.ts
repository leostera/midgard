import { expect, mock, test } from "bun:test";
import { Database } from "bun:sqlite";

const state = { calls: 0, assets: [] as string[], upstream: [] as string[], limited: false, buildsLimited: false, loginLimited: false, accountCalls: [] as string[] };
const domainRequests: Array<{ url: string; body: Record<string, unknown> }> = [];
const attachedDomains = new Set<string>();
const detachedDomains: string[] = [];
globalThis.fetch = (async (input: RequestInfo | URL, init?: RequestInit) => {
	const url = input instanceof Request ? input.url : input instanceof URL ? input.href : input;
	const method = init?.method ?? "GET";
	if (method === "GET") {
		const hostname = new URL(url).searchParams.get("hostname");
		return Response.json({
			success: true,
			result: [...attachedDomains]
				.filter((domain) => hostname === null || domain === hostname)
				.map((domain) => ({ id: `id-${domain}`, hostname: domain, service: "midgard-leostera-dev", enabled: true })),
		});
	}
	if (method === "DELETE") {
		const hostname = decodeURIComponent(new URL(url).pathname.split("/").at(-1)!).replace(/^id-/, "");
		detachedDomains.push(hostname);
		attachedDomains.delete(hostname);
		return Response.json({ success: true, result: null });
	}
	const body = JSON.parse(String(init?.body)) as Record<string, unknown>;
	domainRequests.push({ url, body });
	attachedDomains.add(String(body.hostname));
	return Response.json({
		success: true,
		result: { hostname: body.hostname, service: "midgard-leostera-dev", enabled: true },
	});
}) as typeof fetch;
mock.module("cloudflare:workers", () => ({
	DurableObject: class {
		ctx: unknown;
		env: unknown;
		constructor(ctx: unknown, env: unknown) { this.ctx = ctx; this.env = env; }
	},
	exports: {
		Account: {
			getByName(name: string) {
				return { fetch: async (request: Request) => {
					state.accountCalls.push(`${name}:${new URL(request.url).pathname}`);
					const path = new URL(request.url).pathname;
					if (path === "/start") return Response.json({ ok: true });
					if (path === "/verify") return Response.json({ email: "joe@example.com", token: "b".repeat(64), expires: Date.now() + 1000 });
					if (path === "/auth") return Response.json({ email: "joe@example.com" });
					if (path === "/machine/authorize") return Response.json({ code: "c".repeat(64) });
					if (path === "/machine/exchange") return Response.json({ email: "joe@example.com", token: "d".repeat(64), expires: Date.now() + 1000 });
					return new Response("", { status: 404 });
				} };
			},
		},
		NativeRuntime: {
			getByName(name: string) {
				expect(name).toBe("platform");
				return { fetch: async (request: Request) => {
					state.calls++;
					state.upstream.push(request.url);
					return new Response("<h1>Workers</h1>", { headers: { "content-type": "text/html" } });
				} };
			},
		},
	},
}));
const { default: worker, NativeRuntime, Account } = await import("../src/index.ts");
const env = {
	ASSETS: { fetch: async (request: Request) => {
		state.assets.push(new URL(request.url).pathname);
		return new Response("<!doctype html><h1>Midgard</h1>", { headers: { "content-type": "text/html" } });
	} },
	HTTP_RATE: { limit: async () => ({ success: !state.limited }) },
	DEPLOY_RATE: { limit: async () => ({ success: !state.buildsLimited }) },
	LOGIN_RATE: { limit: async () => ({ success: !state.loginLimited }) },
	CLOUDFLARE_ACCOUNT_ID: "test-account",
	CF_DNS_API_TOKEN: "test-token",
	CLOUDFLARE_WORKER_NAME: "midgard-leostera-dev",
} as unknown as Env;
const visit = (path: string, method = "GET", headers: Record<string, string> = {}) => new Request(`https://midgard.leostera.dev${path}`, {
	method,
	headers: { "cf-connecting-ip": "192.0.2.1", ...headers },
});

function runtimeHarness() {
	const db = new Database(":memory:");
	const requests: Request[] = [];
	let starts = 0;
	let destroys = 0;
	let timeouts = 0;
	const admitted = new Map<string, string>();
	const container = {
		running: false,
		images: { server: "midgard-runtime@sha256:example" },
		start(options: { env: Record<string, string>; instance: string }) {
			expect(options.instance).toBe("standard-2");
			expect(options.env.MIDGARD_INTERNAL_UPLOAD_KEY.length).toBe(64);
			this.running = true;
			admitted.clear();
			starts++;
		},
		async destroy() { destroys++; this.running = false; admitted.clear(); },
		async setInactivityTimeout(value: number) { expect(value).toBe(600_000); timeouts++; },
		getTcpPort(port: number) {
			expect(port).toBe(4000);
			return { fetch: async (request: Request) => {
				requests.push(request);
				const url = new URL(request.url);
				if (url.pathname === "/api/deployments/state") {
					if (!request.headers.get("x-midgard-internal-upload")?.startsWith("Bearer ")) return new Response(null, { status: 403 });
					return Response.json([...admitted].sort(([a], [b]) => a < b ? -1 : a > b ? 1 : 0).map(([slug, digest]) => ({ slug, digest })));
				}
				if (url.pathname.startsWith("/api/deployments/")) {
					const route = request.headers.get("x-midgard-public-route");
					if (route) admitted.set(route, "a".repeat(64));
					return Response.json({ slug: route, digest: "a".repeat(64), modules: 342, path: `/run/${route}/` }, { status: 201 });
				}
				return new Response(url.pathname === "/" ? "<h1>Workers</h1>" : "Hello!", { status: 200 });
			} };
		},
	};
	const sql = {
		exec(query: string, ...values: unknown[]) {
			const statement = db.query(query);
			const bindings = values.map((value) => value instanceof ArrayBuffer ? new Uint8Array(value) : value);
			const readOnly = /^(SELECT|PRAGMA)/i.test(query.trim());
			const result = readOnly ? statement.all(...bindings) : (statement.run(...bindings), []);
			return {
				toArray: () => result,
				one: () => result[0],
				[Symbol.iterator]: function* () { yield* result; },
			};
		},
	};
	const ctx = {
		container,
		storage: { sql, transactionSync: (fn: () => unknown) => db.transaction(fn)() },
		blockConcurrencyWhile: (fn: () => Promise<unknown>) => fn(),
	} as unknown as DurableObjectState;
	return { ctx, container, requests, admitted, sql, starts: () => starts, destroys: () => destroys, timeouts: () => timeouts };
}

test("email login endpoints create a cookie or CLI token without exposing account state", async () => {
	state.accountCalls = [];
	const start = await worker.fetch(visit("/api/login/start", "POST", { "content-type": "application/json" }), env);
	expect(start.status).toBe(400);
	const sent = await worker.fetch(new Request("https://midgard.leostera.dev/api/login/start", { method: "POST", headers: { "cf-connecting-ip": "192.0.2.1", "content-type": "application/json" }, body: JSON.stringify({ email: "joe@example.com" }) }), env);
	expect(sent.status).toBe(200);
	const web = await worker.fetch(new Request("https://midgard.leostera.dev/api/login/verify", { method: "POST", headers: { "cf-connecting-ip": "192.0.2.1", "content-type": "application/json" }, body: JSON.stringify({ email: "joe@example.com", code: "123456", client: "web" }) }), env);
	expect(web.headers.get("set-cookie")).toContain("__Host-midgard_session=");
	const cookie = web.headers.get("set-cookie")!.split(";")[0]!;
	const me = await worker.fetch(new Request("https://midgard.leostera.dev/api/me", { headers: { "cf-connecting-ip": "192.0.2.1", cookie } }), env);
	expect((await me.json()).email).toBe("joe@example.com");
	const cli = await worker.fetch(new Request("https://midgard.leostera.dev/api/login/verify", { method: "POST", headers: { "cf-connecting-ip": "192.0.2.1", "content-type": "application/json" }, body: JSON.stringify({ email: "joe@example.com", code: "123456", client: "cli" }) }), env);
	expect((await cli.json()).token).toMatch(/^[a-f0-9]{64}\.[a-f0-9]{64}$/);
});

test("browser machine authorization redirects to loopback and exchanges a one-time code", async () => {
	const key = "a".repeat(64);
	const secret = "b".repeat(64);
	const state = "e".repeat(64);
	const challenge = "f".repeat(64);
	const response = await worker.fetch(new Request("https://midgard.leostera.dev/api/machines/authorize", {
		method: "POST",
		headers: { "cf-connecting-ip": "192.0.2.1", origin: "https://midgard.leostera.dev", cookie: `__Host-midgard_session=${key}.${secret}`, "content-type": "application/json" },
		body: JSON.stringify({ redirectUri: "http://127.0.0.1:4567/callback", state, challenge, name: "test-machine" }),
	}), env);
	expect(response.status).toBe(200);
	const { redirect } = await response.json() as { redirect: string };
	const callback = new URL(redirect);
	expect(callback.origin).toBe("http://127.0.0.1:4567");
	expect(callback.searchParams.get("state")).toBe(state);
	expect(callback.searchParams.get("code")).toBe(`${key}.${"c".repeat(64)}`);

	const exchanged = await worker.fetch(new Request("https://midgard.leostera.dev/api/machines/exchange", {
		method: "POST", headers: { "cf-connecting-ip": "192.0.2.1", "content-type": "application/json" },
		body: JSON.stringify({ code: callback.searchParams.get("code"), state, verifier: "f".repeat(64) }),
	}), env);
	expect(exchanged.status).toBe(200);
	expect((await exchanged.json() as { token: string }).token).toBe(`${key}.${"d".repeat(64)}`);
});

test("Account DO issues one-time codes, limits retries, and stores only revocable session hashes", async () => {
	const { ctx } = runtimeHarness();
	let mailed = "";
	const account = new Account(ctx, { ...env, EMAIL: { send: async (message: { text: string }) => { mailed = message.text; } } } as unknown as Env);
	const call = (path: string, body: unknown) => account.fetch(new Request(`https://account${path}`, { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body) }));
	expect((await call("/start", { email: "User@example.com" })).status).toBe(200);
	expect(mailed).toContain("sign-in code");
	const code = mailed.match(/code is (\d{6})/)?.[1];
	expect(code).toBeDefined();
	for (let i = 0; i < 4; i++) expect((await call("/verify", { code: "000000", client: "web" })).status).toBe(401);
	const verified = await call("/verify", { code, client: "web" });
	expect(verified.status).toBe(200);
	const { token, email } = await verified.json() as { token: string; email: string };
	expect(email).toBe("user@example.com");
	const rows = ctx.storage.sql.exec("SELECT hash FROM sessions").toArray() as Array<{ hash: string }>;
	expect(rows[0]?.hash).not.toBe(token);
	expect((await call("/auth", { token })).status).toBe(200);
	expect((await call("/auth", { token, revoke: true })).status).toBe(200);
	expect((await call("/auth", { token })).status).toBe(401);
});

test("machine authorization codes are state-bound and single-use", async () => {
	const { ctx } = runtimeHarness();
	const account = new Account(ctx, { ...env, EMAIL: { send: async () => undefined } } as unknown as Env);
	const call = (path: string, body: unknown) => account.fetch(new Request(`https://account${path}`, {
		method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify(body),
	}));
	ctx.storage.sql.exec("INSERT INTO account (email) VALUES (?)", "joe@example.com");
	const state = "a".repeat(64);
	const verifier = "c".repeat(64);
	const challenge = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(verifier)).then((digest) => [...new Uint8Array(digest)].map((byte) => byte.toString(16).padStart(2, "0")).join(""));
	const authorization = await call("/machine/authorize", { state, challenge, name: "test-machine" });
	const { code } = await authorization.json() as { code: string };
	expect(code).toMatch(/^[a-f0-9]{64}$/);
	expect((await call("/machine/exchange", { code, state: "b".repeat(64), verifier })).status).toBe(400);
	expect((await call("/machine/exchange", { code, state, verifier: "d".repeat(64) })).status).toBe(400);
	const exchanged = await call("/machine/exchange", { code, state, verifier });
	expect(exchanged.status).toBe(200);
	const { token } = await exchanged.json() as { token: string };
	expect(token).toMatch(/^[a-f0-9]{64}$/);
	expect((await call("/machine/exchange", { code, state, verifier })).status).toBe(400);
});

test("landing, dashboard, worker detail and assets are served by the Worker asset binding", async () => {
	state.calls = 0;
	state.assets = [];
	for (const path of ["/", "/login", "/dashboard", "/dashboard/machines", "/workers", "/workers/hello_abcd1234567890ab", "/assets/app.css", "/assets/favicon.svg"]) {
		const response = await worker.fetch(visit(path), env);
		expect(response.status).toBe(200);
		expect(response.headers.get("cache-control")).toBe(path.startsWith("/assets/") ? "public, max-age=31536000, immutable" : "no-store");
	}
	expect(state.assets).toEqual(["/", "/", "/", "/", "/", "/", "/assets/app.css", "/assets/favicon.svg"]);
	expect((await worker.fetch(visit("/api/deployments/ready"), env)).status).toBe(204);
	expect(state.calls).toBe(1);
});

test("worker subdomains mask internal /run routes and public /run paths are rejected", async () => {
	state.calls = 0;
	state.upstream = [];
	const host = "hello_0123456789abcdef".replaceAll("_", "-") + ".midgard.leostera.dev";
	const response = await worker.fetch(new Request(`https://${host}/hello/joe`, {
		headers: { "cf-connecting-ip": "192.0.2.1" },
	}), env);
	expect(response.status).toBe(200);
	expect(state.upstream).toEqual(["https://midgard.leostera.dev/run/hello_0123456789abcdef/hello/joe"]);

	state.calls = 0;
	expect((await worker.fetch(visit("/run/hello_0123456789abcdef/hello/joe"), env)).status).toBe(404);
	expect(state.calls).toBe(0);
});

test("public worker inventory is served by the runtime API", async () => {
	state.calls = 0;
	const response = await worker.fetch(visit("/api/workers"), env);
	expect(response.status).toBe(200);
	expect(state.calls).toBe(1);
});

test("inventory reads restore shipments and repair missing Worker domains", async () => {
	domainRequests.length = 0;
	attachedDomains.clear();
	const { ctx, sql, starts } = runtimeHarness();
	const runtime = new NativeRuntime(ctx, env);
	const bytes = new Uint8Array([1, 2, 3]);
	const checksum = Array.from(new Uint8Array(await crypto.subtle.digest("SHA-256", bytes)), (byte) => byte.toString(16).padStart(2, "0")).join("");
	const slug = "hello_0123456789abcdef";
	sql.exec("INSERT INTO shipments (slug, app, digest, size, checksum, active, domain_attached) VALUES (?, ?, ?, ?, ?, 1, 1)", slug, "hello", "a".repeat(64), bytes.byteLength, checksum);
	sql.exec("INSERT INTO chunks (slug, part, data) VALUES (?, 0, ?)", slug, bytes.buffer);

	const response = await runtime.fetch(new Request("https://midgard.leostera.dev/api/workers"));
	const body = await response.json() as { workers: Array<{ slug: string }> };
	expect(response.status).toBe(200);
	expect(body.workers.map(({ slug }) => slug)).toEqual([slug]);
	expect(starts()).toBe(1);
	expect(domainRequests).toHaveLength(1);
	expect(domainRequests[0]?.body.hostname).toBe("hello-0123456789abcdef.midgard.leostera.dev");
});

test("unrelated writes and unknown paths never reach the backend", async () => {
	state.calls = 0;
	for (const [path, method] of [["/workers", "POST"], ["/workers/new", "GET"], ["/erlang", "GET"], ["/gleam", "GET"], ["/_midgard/operator/execute-probe", "POST"], ["/bad", "GET"]]) {
		expect((await worker.fetch(visit(path, method), env)).status).toBe(404);
	}
	expect(state.calls).toBe(0);
});

test("public uploads and calls are rate limited before entering the DO", async () => {
	state.calls = 0;
	expect((await worker.fetch(new Request("https://midgard.leostera.dev/"), env)).status).toBe(403);
	state.limited = true;
	expect((await worker.fetch(visit("/"), env)).status).toBe(429);
	state.limited = false;
	state.buildsLimited = true;
	expect((await worker.fetch(visit("/api/deployments/hello", "POST"), env)).status).toBe(429);
	state.buildsLimited = false;
	expect(state.calls).toBe(0);
});

test("a DO restart renews the ten-minute idle period for a surviving container", async () => {
	const { ctx, container, timeouts } = runtimeHarness();
	container.running = true;
	new NativeRuntime(ctx, env);
	await Promise.resolve();
	expect(timeouts()).toBe(1);
});

test("a DO restart reuses only the exact admitted digest set in a surviving Container", async () => {
	const { ctx, container, admitted, requests, starts, destroys } = runtimeHarness();
	const runtime = new NativeRuntime(ctx, env);
	await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/ready"));
	const upload = await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/hello", {
		method: "POST", headers: { "content-type": "application/vnd.midgard.shipment.v1" }, body: new Uint8Array([0, 1]),
	}));
	const { slug } = await upload.json() as { slug: string };
	expect(starts()).toBe(1);

	const surviving = new NativeRuntime(ctx, env);
	expect((await surviving.fetch(new Request("https://midgard.leostera.dev/"))).status).toBe(200);
	expect(starts()).toBe(1);
	expect(destroys()).toBe(0);
	expect(requests.at(-2)?.url).toEndWith("/api/deployments/state");

	// Missing or mismatched Isolates cannot be reported live after a DO eviction.
	admitted.set(slug, "b".repeat(64));
	const stale = new NativeRuntime(ctx, env);
	expect((await stale.fetch(new Request("https://midgard.leostera.dev/"))).status).toBe(200);
	expect(destroys()).toBe(1);
	expect(starts()).toBe(2);
	expect(admitted.get(slug)).toBe("a".repeat(64));
	container.running = false;
});

test("a DO restart replaces a surviving Container running a different runtime image", async () => {
	const { ctx, container, admitted, starts, destroys } = runtimeHarness();
	const runtime = new NativeRuntime(ctx, env);
	await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/ready"));
	const upload = await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/hello", {
		method: "POST", headers: { "content-type": "application/vnd.midgard.shipment.v1" }, body: new Uint8Array([0, 1]),
	}));
	const { slug } = await upload.json() as { slug: string };
	expect([starts(), destroys()]).toEqual([1, 0]);

	// A Worker deploy with a new image: the surviving Container is replaced
	// and its shipments re-admitted, even though its digests still match.
	container.images = { server: "midgard-runtime@sha256:next" };
	const upgraded = new NativeRuntime(ctx, env);
	expect((await upgraded.fetch(new Request("https://midgard.leostera.dev/"))).status).toBe(200);
	expect([starts(), destroys()]).toEqual([2, 1]);
	expect(admitted.get(slug)).toBe("a".repeat(64));

	// The new image is recorded, so the next DO restart reuses it.
	const again = new NativeRuntime(ctx, env);
	expect((await again.fetch(new Request("https://midgard.leostera.dev/"))).status).toBe(200);
	expect([starts(), destroys()]).toEqual([2, 1]);
	container.running = false;
});

test("anonymous uploads receive immutable routes and recover exact stored bytes", async () => {
	domainRequests.length = 0;
	attachedDomains.clear();
	const { ctx, container, requests, starts, destroys } = runtimeHarness();
	const runtime = new NativeRuntime(ctx, env);
	expect((await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/ready"))).status).toBe(204);
	const body = new Uint8Array([0, 1, 2, 255]);
	const request = new Request("https://midgard.leostera.dev/api/deployments/hello", {
		method: "POST", headers: { "content-type": "application/vnd.midgard.shipment.v1" }, body,
	});
	const response = await runtime.fetch(request);
	expect(response.status).toBe(201);
	const result = await response.json() as { slug: string };
	expect(result.slug).toMatch(/^hello_[0-9a-f]{16}$/);
	expect(domainRequests[0]?.url).toBe("https://api.cloudflare.com/client/v4/accounts/test-account/workers/domains");
	expect(domainRequests[0]?.body).toMatchObject({
		hostname: `${result.slug.replaceAll("_", "-")}.midgard.leostera.dev`,
		service: "midgard-leostera-dev",
		zone_name: "leostera.dev",
		enabled: true,
		previews_enabled: false,
	});
	const inventory = await runtime.fetch(new Request("https://midgard.leostera.dev/api/workers"));
	const listed = await inventory.json() as { workers: Array<{ slug: string; name: string; url: string; digest: string; size: number }> };
	expect(listed.workers).toEqual([{
		slug: result.slug,
		name: "hello",
		url: `https://${result.slug.replaceAll("_", "-")}.midgard.leostera.dev/`,
		digest: "a".repeat(64),
		size: body.byteLength,
	}]);
	const detail = await runtime.fetch(new Request(`https://midgard.leostera.dev/api/workers/${result.slug}`));
	expect(await detail.json()).toEqual(listed.workers[0]);
	expect((await runtime.fetch(new Request("https://midgard.leostera.dev/api/workers/hello_0000000000000000"))).status).toBe(404);
	expect(requests[1]?.headers.get("x-midgard-internal-upload")?.startsWith("Bearer ")).toBe(true);
	expect(requests[1]?.headers.get("authorization")).toBeNull();
	expect(new Uint8Array(await requests[1]!.arrayBuffer())).toEqual(body);

	const updated = await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/hello", {
		method: "POST", headers: { "content-type": "application/vnd.midgard.shipment.v1" }, body: new Uint8Array([3, 4]),
	}));
	expect(updated.status).toBe(201);
	const newRoute = (await updated.json() as { slug: string }).slug;
	expect(newRoute).not.toBe(result.slug);
	expect(starts()).toBe(1);

	container.running = false;
	const afterRestart = new NativeRuntime(ctx, env);
	const call = await afterRestart.fetch(new Request(`https://midgard.leostera.dev/run/${result.slug}/hello`, {
		headers: { authorization: "attacker", "x-midgard-internal-upload": "Bearer fake", cookie: "a=b" },
	}));
	expect(await call.text()).toBe("Hello!");
	expect(starts()).toBe(2);
	expect(destroys()).toBe(0);
	expect(new Uint8Array(await requests[4]!.arrayBuffer())).toEqual(body);
	expect(new Uint8Array(await requests[5]!.arrayBuffer())).toEqual(new Uint8Array([3, 4]));
	expect(requests[6]?.headers.get("authorization")).toBeNull();
	expect(requests[6]?.headers.get("cookie")).toBeNull();
	expect(requests[6]?.headers.get("x-midgard-internal-upload")).toBeNull();
});

test("there is no cap on the number of live workers", async () => {
	attachedDomains.clear();
	const { ctx, container } = runtimeHarness();
	const runtime = new NativeRuntime(ctx, env);
	for (let index = 0; index < 40; index++) {
		const response = await runtime.fetch(new Request(`https://midgard.leostera.dev/api/deployments/app${index}`, {
			method: "POST", headers: { "content-type": "application/vnd.midgard.shipment.v1" }, body: new Uint8Array([1]),
		}));
		expect(response.status).toBe(201);
	}
	const listed = await (await runtime.fetch(new Request("https://midgard.leostera.dev/api/workers"))).json() as { workers: unknown[] };
	expect(listed.workers.length).toBe(40);
	container.running = false;
});

test("retired workers are deleted, detached, and refused on restore", async () => {
	attachedDomains.clear();
	detachedDomains.length = 0;
	const { ctx, container, requests, admitted } = runtimeHarness();
	const runtime = new NativeRuntime(ctx, env);
	const kept = await runtime.fetch(new Request("https://midgard.leostera.dev/api/deployments/gleam_worker", {
		method: "POST", headers: { "content-type": "application/vnd.midgard.shipment.v1" }, body: new Uint8Array([1]),
	}));
	const keptSlug = (await kept.json() as { slug: string }).slug;
	const retired = "amber_worker_16f327441c6fc766";
	ctx.storage.sql.exec("INSERT INTO shipments (slug, app, digest, size, checksum, active) VALUES (?, 'amber_worker', ?, 1, 'x', 1)", retired, "a".repeat(64));
	ctx.storage.sql.exec("INSERT INTO chunks (slug, part, data) VALUES (?, 0, ?)", retired, new Uint8Array([1]).buffer);
	admitted.set(retired, "a".repeat(64));
	attachedDomains.add("amber-worker-16f327441c6fc766.midgard.leostera.dev");

	// A new Durable Object instance (as after a deploy) prunes before restoring.
	const restarted = new NativeRuntime(ctx, env);
	const listed = await (await restarted.fetch(new Request("https://midgard.leostera.dev/api/workers"))).json() as { workers: Array<{ slug: string }> };
	expect(listed.workers.map((worker) => worker.slug)).toEqual([keptSlug]);
	expect(ctx.storage.sql.exec("SELECT count(*) AS n FROM chunks WHERE slug = ?", retired).one()).toEqual({ n: 0 });
	expect(detachedDomains).toEqual(["amber-worker-16f327441c6fc766.midgard.leostera.dev"]);
	expect(admitted.has(retired)).toBe(false);

	const before = requests.length;
	expect((await restarted.fetch(new Request(`https://midgard.leostera.dev/run/${retired}/`))).status).toBe(404);
	expect(requests.length).toBe(before);
	expect(await (await restarted.fetch(new Request(`https://midgard.leostera.dev/run/${keptSlug}/`))).text()).toBe("Hello!");
	container.running = false;
});
