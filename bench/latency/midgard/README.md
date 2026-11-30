# Midgard isolate SUT

This target reuses [`examples/hello_worker`](../../../examples/hello_worker/README.md), which implements the benchmark's `/hello`, `/json`, and `/echo` routes. The isolate and Fly app should return the same status and response bytes for those cases.

Build/deploy it with the same pinned Elixir toolchain and Midgard CLI setup described in the example README:

```sh
./bench/latency/midgard/deploy.sh
```

The script prints the newly assigned immutable isolate URL and an `ISOLATE_URL` export command. Because every Midgard deployment has a new URL, deploy a fresh isolate for each cold-start trial. Request latency testing itself is run from the repository root with `node bench/latency/benchmark.mjs`.
