# Fly.io regular-container SUT

This is the full Elixir/OTP comparison service. It runs Bandit in a Fly Machine and implements the same `/hello`, `/json`, and `/echo` request/response contract as the Midgard worker. The implementations are separate, so the measurement includes the normal Plug/Cowboy application stack as well as provider networking and runtime overhead; it is not a synthetic VM-only microbenchmark.

## First deploy

Install `flyctl`, authenticate, and create an app name that is available in your Fly organization. The local release build requires Elixir with Erlang/OTP 29, matching the runtime image:

```sh
flyctl auth login
flyctl apps create <your-unique-app-name>
```

Then deploy it:

```sh
FLY_APP=<your-unique-app-name> ./bench/latency/fly/deploy.sh
```

The deploy script builds the Elixir release locally with host Erlang/OTP 29, then packages that release into a small `linux/amd64` Erlang runtime image and deploys it with Fly's local Docker builder. It prints the `FLY_URL` export command. The runtime image runs the full Elixir release on OTP 29; the compiler and Hex dependencies are not included. The app configuration uses `ord` as its default region; edit `primary_region` in `fly.toml` if another region better matches your client. To compare providers fairly, keep the isolate and Fly service close to the same client region.

The Fly app is configured for one machine with automatic stopping disabled during the benchmark. This avoids routing steady-state samples to a second stopped machine and mixing its startup delay into latency percentiles. The machine remains billable until stopped or the app is destroyed; the benchmark preflights both endpoints before collecting samples. Cold-start results should be recorded separately as described in the latency benchmark README.

Deployments and running Machines may incur Fly.io charges. Destroy the app when finished:

```sh
flyctl apps destroy <your-unique-app-name>
```
