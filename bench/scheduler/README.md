# Scheduler benchmark

**Question.** When a host runs many Isolates on one Engine, do they use all the
cores, and what does the scheduler cost them? Each Isolate runs on one worker
at a time (RFD0001). The question is how well M Isolates spread over N workers.

**Baseline.** libbeam `00ae577b` (RFD0001's multithreaded Engine: a shared FIFO
ready queue under the Engine mutex, with timed worlds polled every 1 ms). It
ran on an Apple M4 Pro (8 performance + 4 efficiency cores) under macOS 26.7.3,
with a background load average of 5–6. The raw data is in
[`bench/results/`](../results/), and every file records its commit, machine,
load and configuration.

## Running it

```sh
cargo bench -p libbeam-tests --bench scheduler                    # all suites, host blocks
cargo bench -p libbeam-tests --bench scheduler -- --host-wait=spin
cargo bench -p libbeam-tests --bench scheduler -- --suites=echo --workers=1,12 --in-flight=64
cargo bench -p libbeam-tests --bench scheduler -- --workers=1,2,4,8,16,32  # a 32-core host
uv run --with matplotlib bench/scheduler/report.py OUT_DIR before-*.json after-*.json
```

Cargo builds it with libbeam optimised and its assertions off, as for a
release. `cargo run -p libbeam-regen` compiles `sched_work.beam`.

Results go to `bench/results/scheduler-<UTC time>.json` unless you pass
`--out`. Each file records the commit, CPU, OS, load average and power mode, on
macOS, Linux and Windows. `report.py` groups runs by commit, and writes `SUMMARY.md` and the
charts to `OUT_DIR`.

## What it measures

Each point uses a fresh Engine with `--workers` threads. It warms up for
500 ms, then measures a 3 s window. The workload,
[`sched_work.erl`](sched_work.erl), runs through the public C++ API, which is
how a host such as midgard drives libbeam.

| suite | workload | reports |
|---|---|---|
| `cpu` | twice the most workers in Isolates (24 by default, `--cpu-isolates`); each call spins 2,500 allocation-free iterations (about 2 ms) | calls/s, latency, cores busy |
| `echo` | 64 Isolates; no-op calls with 1–256 in flight | calls/s, p50/p99, host CPU |
| `timers` | 100 or 1000 idle Isolates, each with a process waking every 10 ms | wakeup lateness, ticks lost, cores busy |
| `ping` | 1–8 pairs of bound Isolates; each call does 1000 round trips | round trips/s, cores busy |

One host thread generates load, because a C++ handle belongs to the thread
that created it. It keeps a fixed number of calls in flight, round-robin over
the Isolates. `--host-wait=block` (the default) waits on the oldest call with
`Call::wait_until`, as a host does. `--host-wait=spin` polls every call. That
takes the host's wait out of the latency, but competes for the locks under
test. `host_thread_cores` near 1.0 means the generator, not the Engine, is the
limit. The guest measures timer lateness and each Isolate's window on its own
monotonic clock.

## Results at `00ae577b`

Medians of 3 block runs and 2 spin runs. See [`SUMMARY.md`](../results/SUMMARY.md)
for every point.

![CPU scaling](../results/cpu-scaling.svg)

**CPU-bound Isolates scale with the cores.** They reach 7.1× on 8 workers and
9.4× on 12, against 8 P-cores plus 4 slower E-cores. This part already holds:
many Isolates do run across many cores.

![No-op calls](../results/echo-throughput.svg)

**A blocking host waits about 1.6 ms for every call.** With one call in
flight, a no-op call takes 1.6 ms (p99 1.7 ms), so throughput stays near 650
calls/s on any worker count. A spinning host sees 13 µs and about 60k calls/s.
`Call::wait_until` polls `beam_call_poll` and sleeps up to 1 ms in between
(`wait_tick` in `src/engine.cpp`). macOS rounds that sleep up to about 1.5 ms.

**Adding workers makes short calls slower.** 2 workers peak at about 500k
calls/s. 4 workers manage about 200k and 8–12 about 130k, and p99 at 64 in
flight grows from 0.13 ms to 0.53 ms. Every schedule and every pop takes the
one Engine mutex and signals its condition variable, so more workers mean more
contention and more wakeups. The host thread is at about 0.9 cores in those
runs, mostly in `pthread_cond_signal` and the mutex handoff inside
`beam_world_schedule`.

![Timers](../results/timers.svg)

**Timers are late, lose ticks and burn CPU while idle.** 100 Isolates, each
waking every 10 ms, are 0.74 ms late on average (4 ms worst) and lose 7% of
their ticks. They keep 0.8 of a core busy doing nothing else. At 1000 Isolates
they are 1.2 ms late, lose 11% and burn 5.3 cores. Timed worlds sit on a list
that one worker rescans every 1 ms, whether or not a deadline is due.

![Ping-pong](../results/ping-scaling.svg)

**Cross-Isolate messaging doesn't scale.** One pair does 79k round trips/s on
1.9 cores. Eight pairs together do 72k, or 9k each, while burning 7.7 cores.
Every delivery goes through the shared ready queue and the Engine mutex.

## RFD0002 phase 1: `b5a31717` → `05406ab6`

The files are in [`results/rfd0002/`](../results/rfd0002/SUMMARY.md). Each
commit has 3 block runs and 2 spin runs, made on one machine in one sitting
(Low Power Mode, load average 4–7). `b5a31717` has the same scheduler as
`00ae577b`. `05406ab6` was then reworded to `59b9c4cc`, with an identical
tree, so the results keep the hash they were measured at.

| metric | `b5a31717` | `05406ab6` | target | met |
|---|---:|---:|---:|:---:|
| no-op call, 1 in flight, host blocks, p50 | 1.54 ms | 3.9 µs | ≤ 50 µs | yes |
| no-op calls, 64 in flight, 12 workers | 129k/s | 293k/s | ≥ 500k/s, never below the 2-worker figure (423k) | no |
| timer lateness, 1000 Isolates, mean | 1.14 ms | 0.18 ms | ≤ 0.2 ms | yes |
| idle CPU, 1000 Isolates ticking every 10 ms | 5.4 cores | 2.3–2.7 cores | ≤ 1 core | no |
| ping-pong, 8 pairs vs 1 pair | 0.9× | 0.6× (but 1 pair is 3.7× faster) | ≥ 4× | no |
| CPU-bound, 12 workers vs 1 | 9.5× | 10.9× | ≥ 9× | yes |

![No-op calls](../results/rfd0002/echo-throughput.svg)
![Timers](../results/rfd0002/timers.svg)
![Ping-pong](../results/rfd0002/ping-scaling.svg)

What's left is mostly the one Engine mutex. Every push, pop and park still
takes it, so short calls stop scaling past 2 workers, and 8 ping pairs
contend for it. OTP itself keeps 1000 such processes ticking on 0.15 cores,
which shows how much there is to win. Those targets are RFD0002 phase 2:
per-worker run queues.

**The CPU suite's absolute calls/s depend on code layout.** `05406ab6` does
376 calls/s on 1 worker, against 561 at `b5a31717`. Yet the same source with
an unused 64-byte function added to `executor.c`, which moves the interpreter
by 0x44 bytes, does 533–563. So does a build that only changes
`MAX_SPINNERS`. The worker is equally busy in all of them. Compare CPU
builds by their scaling ratio, or across a few layouts, not by calls/s from
one binary.

**A quantum is usually one slice.** On 1 worker the cpu suite ran 197,800
quanta for 197,752 slices. A world ends its quantum when a host waits for its
lock, and a host blocked on the oldest call still polls the rest. That
predates RFD0002. It caps how long a world keeps its core, and costs two lock
round trips per 128 reductions.

## Targets for the next scheduler

Each target is set against these numbers, with headroom. The point is to fix
what the scheduler costs without losing CPU scaling.

| metric | `00ae577b` | target |
|---|---:|---:|
| no-op call, 1 in flight, host blocks, p50 | 1.6 ms | ≤ 50 µs |
| no-op calls, 64 in flight, 12 workers | 126k/s | ≥ 500k/s, never below the 2-worker figure |
| timer lateness, 1000 Isolates, mean | 1.17 ms | ≤ 0.2 ms |
| idle CPU, 1000 Isolates ticking every 10 ms | 5.3 cores | ≤ 1 core |
| ping-pong, 8 pairs vs 1 pair | 0.9× | ≥ 4× |
| CPU-bound, 12 workers vs 1 | 9.4× | ≥ 9× |
