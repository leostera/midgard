# Scheduler bench on Linux and Windows (RFD0003)

**Question.** With the platform layer, does `bench/scheduler` run on Linux
and Windows, does throughput scale with workers there, and does either OS
show a pathology that macOS doesn't?

**Answer.** It runs on both, and CPU-bound work scales with workers on both.
Windows has one pathology: with a single worker and 64 or more calls in
flight, no-op calls drop to 17–18k/s with a p99 of 28–45 ms, about two or
three 15.6 ms ticks. With two or more workers it disappears. That points at
a wait that still rounds to the system tick (see Follow-up).

These are portability runs, not performance results. There is no earlier
Linux or Windows baseline to compare with, and both machines were busy (see
Conditions). Don't compare them with the macOS numbers in `../SUMMARY.md`:
the hardware differs.

## Runs

| OS | commit | runs | workers | report |
|---|---|---|---|---|
| Ubuntu 26.04.1, Linux 7.0, GCC | `b755b875` | 2 × block | 1–32 | [linux/SUMMARY.md](linux/SUMMARY.md) |
| Windows 10.0.26300, clang-cl | `ac3e1890` | 2 × block | 1–16 | [windows/SUMMARY.md](windows/SUMMARY.md) |

`ac3e1890` only fixes how the bench saves its results on Windows
(`std::filesystem::rename`); libbeam is the same as at `b755b875`.

Reproduce:

```sh
bazel run --config=release //bench:scheduler_bench -- --workers=1,2,4,8,16,32  # Linux
bazel run --config=release //bench:scheduler_bench -- --workers=1,2,4,8,16     # Windows
uv run --with matplotlib bench/scheduler/report.py OUT_DIR RUN.json...
```

## Conditions

- **Linux:** starbase_2, an AMD Threadripper 2990WX (32 cores, 64
  threads), `schedutil` governor. The machine is shared: other users' Rust
  builds kept the load average at 22–31 during the runs, each JSON records
  the load at its start.
- **Windows:** a KVM guest with 16 vCPUs on the same host, Balanced power
  plan, run after the Linux runs had finished, under the same outside
  load. Windows has no load average to record.

## Results (median of 2 runs)

| | Linux, 1 → 32 workers | Windows, 1 → 16 workers |
|---|---:|---:|
| CPU-bound calls/s | 1,275 → 31,502 (24.7×) | 774 → 9,074 (11.7×) |
| No-op calls/s, 64 in flight | 119k → 230k | 17k → 155k |
| Timer lateness, 1000 Isolates (mean / max) | 0.24 / 1.96 ms | 0.63 / 10.63 ms |
| Ping-pong round trips/s, 8 pairs | 798,594 | 841,960 |

## Follow-up

- Find the Windows wait behind the single-worker no-op latency. Suspects:
  the host's timed `SleepConditionVariableSRW`, which rounds up to the tick,
  or a worker that only wakes at its waiter's timer. Then measure on
  quieter hardware, ideally Windows on bare metal.
- Rerun both platforms when starbase_2 is idle.
