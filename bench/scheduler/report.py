"""Summarize and chart scheduler_bench results.

    uv run --with matplotlib bench/scheduler/report.py bench/results/baseline-*.json

Points are grouped by host_wait; each value is the median over the runs given,
with the min and max as error bars. Charts go next to the first input file.
"""
import json
import statistics
import sys
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402

runs = [json.loads(Path(p).read_text()) for p in sys.argv[1:]]
if not runs:
    sys.exit(__doc__)
out_dir = Path(sys.argv[1]).parent
commits = sorted({r["commit"][:8] for r in runs})
machine = runs[0]["machine"]
waits = defaultdict(int)
for run in runs:
    waits[run["config"]["host_wait"]] += 1
run_counts = " + ".join(f"{n} {w}" for w, n in sorted(waits.items())) + " runs"


def series(suite, key, x, value, wait="block", where=lambda p: True):
    """{key value: ([x], [median], [min], [max])} over the runs with `wait`."""
    grouped = defaultdict(lambda: defaultdict(list))
    for run in runs:
        if run["config"]["host_wait"] != wait:
            continue
        for p in run["points"]:
            if p["suite"] == suite and where(p):
                grouped[p.get(key) if key else None][p[x]].append(value(p))
    result = {}
    for k, by_x in grouped.items():
        xs = sorted(by_x)
        result[k] = (xs, [statistics.median(by_x[v]) for v in xs],
                     [min(by_x[v]) for v in xs], [max(by_x[v]) for v in xs])
    return dict(sorted(result.items(), key=lambda kv: (kv[0] is None, kv[0])))


def plot(ax, data, label, **style):
    xs, med, lo, hi = data
    ax.errorbar(xs, med, yerr=[[m - l for m, l in zip(med, lo)], [h - m for m, h in zip(med, hi)]],
                marker="o", capsize=3, label=label, **style)


def finish(fig, ax, name, title, xlabel, ylabel, legend="best"):
    ax.set_title(title, fontsize=11)
    ax.set_xlabel(xlabel)
    ax.set_ylabel(ylabel)
    ax.grid(alpha=0.3)
    ax.legend(fontsize=7, loc=legend, ncol=2)
    fig.text(0.99, 0.01, f"libbeam {', '.join(commits)} · {machine} · {run_counts}, median, min–max",
             ha="right", fontsize=7, color="gray")
    fig.tight_layout(rect=(0, 0.03, 1, 1))
    fig.savefig(out_dir / name)
    plt.close(fig)


lines = [f"# Scheduler baseline: libbeam {', '.join(commits)}, {machine}", ""]

# 1. CPU-bound Isolates: calls per second against workers, with linear scaling.
cpu = series("cpu", None, "workers", lambda p: p["ops_per_second"])[None]
cores = series("cpu", None, "workers", lambda p: p["process_cores"])[None]
fig, ax = plt.subplots(figsize=(6, 4))
plot(ax, cpu, "measured")
ax.plot(cpu[0], [cpu[1][0] * w for w in cpu[0]], "--", color="gray", label="linear from 1 worker")
finish(fig, ax, "cpu-scaling.svg", "24 CPU-bound Isolates, 2,500-iteration calls",
       "worker threads", "calls / s")
lines += ["## CPU-bound", "", "| workers | calls/s | speedup | cores busy |", "|---:|---:|---:|---:|"]
for w, c, k in zip(cpu[0], cpu[1], cores[1]):
    lines.append(f"| {w} | {c:,.0f} | {c / cpu[1][0]:.1f}× | {k:.1f} |")

# 2. Echo: no-op calls per second against workers, one line per in-flight depth.
fig, ax = plt.subplots(figsize=(7, 4.5))
for wait, style in (("block", {}), ("spin", {"linestyle": ":"})):
    for depth, data in series("echo", "in_flight", "workers", lambda p: p["ops_per_second"], wait).items():
        plot(ax, data, f"{depth} in flight, host {wait}s", **style)
ax.set_yscale("log")
ax.set_ylim(top=1e7)
finish(fig, ax, "echo-throughput.svg", "No-op calls over 64 Isolates", "worker threads", "calls / s (log)",
       legend="upper center")
lines += ["", "## No-op calls (64 Isolates)", "",
          "| host wait | in flight | " + " | ".join(f"{w} workers" for w in cpu[0]) + " |",
          "|---|---:|" + "---:|" * len(cpu[0])]
for wait in ("block", "spin"):
    for depth, data in series("echo", "in_flight", "workers", lambda p: p["ops_per_second"], wait).items():
        p99 = series("echo", "in_flight", "workers", lambda p: p["p99_ms"], wait)[depth]
        cells = [(f"{c / 1000:,.0f}k" if c >= 10_000 else f"{c / 1000:.1f}k") + f" ({l:.2f} ms)" for c, l in zip(data[1], p99[1])]
        lines.append(f"| {wait} | {depth} | " + " | ".join(cells) + " |")
lines.append("")
lines.append("Each cell is calls/s (p99 latency).")

# 3. Timers: lateness and CPU for idle Isolates that wake every 10 ms.
timers = defaultdict(list)
for run in runs:
    if run["config"]["host_wait"] == "block":
        for p in run["points"]:
            if p["suite"] == "timers":
                timers[p["isolates"]].append(p)
fig, (left, right) = plt.subplots(1, 2, figsize=(8, 3.6))
counts = sorted(timers)
labels = [str(c) for c in counts]
mean_late = [statistics.median(p["mean_late_ms"] for p in timers[c]) for c in counts]
max_late = [statistics.median(p["max_late_ms"] for p in timers[c]) for c in counts]
busy = [statistics.median(p["process_cores"] for p in timers[c]) for c in counts]
lost = [statistics.median(1 - p["ticks"] / p["ticks_expected"] for p in timers[c]) for c in counts]
left.bar([i - 0.2 for i in range(len(counts))], mean_late, 0.4, label="mean")
left.bar([i + 0.2 for i in range(len(counts))], max_late, 0.4, label="max")
left.set_xticks(range(len(counts)), labels)
left.set_xlabel("Isolates, each waking every 10 ms")
left.set_ylabel("wakeup lateness (ms)")
left.legend(fontsize=8)
left.grid(alpha=0.3, axis="y")
right.bar(labels, busy, color="tab:red")
right.set_xlabel("Isolates, each waking every 10 ms")
right.set_ylabel("cores busy while otherwise idle")
right.grid(alpha=0.3, axis="y")
fig.suptitle("Timer wakeups", fontsize=11)
fig.text(0.99, 0.01, f"libbeam {', '.join(commits)} · {machine} · median of {len(timers[counts[0]])} runs",
         ha="right", fontsize=7, color="gray")
fig.tight_layout(rect=(0, 0.03, 1, 1))
fig.savefig(out_dir / "timers.svg")
plt.close(fig)
lines += ["", "## Timers (12 workers, 10 ms period)", "",
          "| Isolates | mean late | max late | ticks lost | cores busy |", "|---:|---:|---:|---:|---:|"]
for c, m, x, l, b in zip(counts, mean_late, max_late, lost, busy):
    lines.append(f"| {c} | {m:.2f} ms | {x:.2f} ms | {l:.0%} | {b:.1f} |")

# 4. Ping-pong between bound Isolates: total round trips against pairs.
ping = series("ping", None, "pairs", lambda p: p["round_trips_per_second"])[None]
ping_cores = series("ping", None, "pairs", lambda p: p["process_cores"])[None]
fig, ax = plt.subplots(figsize=(6, 4))
plot(ax, ping, "measured, all pairs")
ax.plot(ping[0], [ping[1][0] * n for n in ping[0]], "--", color="gray", label="linear from 1 pair")
finish(fig, ax, "ping-scaling.svg", "Cross-Isolate ping-pong, 12 workers", "Isolate pairs", "round trips / s")
lines += ["", "## Cross-Isolate ping-pong (12 workers)", "",
          "| pairs | round trips/s | per pair | cores busy |", "|---:|---:|---:|---:|"]
for n, r, k in zip(ping[0], ping[1], ping_cores[1]):
    lines.append(f"| {n} | {r:,.0f} | {r / n:,.0f} | {k:.1f} |")

(out_dir / "SUMMARY.md").write_text("\n".join(lines) + "\n")
print("\n".join(lines))
