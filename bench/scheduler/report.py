"""Summarize and chart scheduler_bench results, comparing commits.

    uv run --with matplotlib bench/scheduler/report.py OUT_DIR results/*.json

Runs are grouped by libbeam commit (in the order first seen) and host_wait.
Each value is the median over a group's runs, with the min and max as error
bars. Writes SUMMARY.md and one SVG per suite to OUT_DIR.
"""
import json
import statistics
import sys
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("svg")
import matplotlib.pyplot as plt  # noqa: E402

if len(sys.argv) < 3:
    sys.exit(__doc__)
out_dir = Path(sys.argv[1])
out_dir.mkdir(parents=True, exist_ok=True)
runs = [json.loads(Path(p).read_text()) for p in sys.argv[2:]]
commits = []
for run in runs:
    if run["commit"][:8] not in commits:
        commits.append(run["commit"][:8])
machine = runs[0]["machine"]
# Sizes come from the runs; the CPU suite's default grew with --workers.
config = runs[0]["config"]
cpu_isolates = config["cpu_isolates"]
echo_isolates = config["echo_isolates"]
fixed_workers = config["workers"][-1]  # timers and ping run with the last worker count
period = config["timer_period_ms"]
counts = defaultdict(int)
for run in runs:
    counts[(run["commit"][:8], run["config"]["host_wait"])] += 1
provenance = " · ".join(
    f"{c}: " + ", ".join(f"{counts[(c, w)]} {w}" for w in ("block", "spin") if counts[(c, w)])
    for c in commits) + f" · {machine}"


def points(commit, suite, wait="block"):
    for run in runs:
        if run["commit"][:8] == commit and run["config"]["host_wait"] == wait:
            yield from (p for p in run["points"] if p["suite"] == suite)


def series(commit, suite, x, value, wait="block", where=lambda p: True):
    """(xs, median, min, max) of value over x."""
    by_x = defaultdict(list)
    for p in points(commit, suite, wait):
        if where(p):
            by_x[p[x]].append(value(p))
    xs = sorted(by_x)
    return (xs, [statistics.median(by_x[v]) for v in xs],
            [min(by_x[v]) for v in xs], [max(by_x[v]) for v in xs])


def keys(suite, key):
    return sorted({p[key] for c in commits for p in points(c, suite)})


def plot(ax, data, label, **style):
    xs, med, lo, hi = data
    ax.errorbar(xs, med, yerr=[[m - l for m, l in zip(med, lo)], [h - m for m, h in zip(med, hi)]],
                marker="o", capsize=3, label=label, **style)


def finish(fig, ax, name, title, xlabel, ylabel):
    ax.set_title(title, fontsize=11)
    ax.set_xlabel(xlabel)
    ax.set_ylabel(ylabel)
    ax.grid(alpha=0.3)
    ax.legend(fontsize=7, ncol=2)
    fig.text(0.99, 0.01, provenance + " · median, min–max", ha="right", fontsize=6, color="gray")
    fig.tight_layout(rect=(0, 0.03, 1, 1))
    fig.savefig(out_dir / name)
    plt.close(fig)


styles = ["-", "--", ":", "-."]
lines = [f"# Scheduler benchmark: {', '.join(commits)}", "", provenance, ""]

# 1. CPU-bound Isolates.
fig, ax = plt.subplots(figsize=(6, 4))
lines += [f"## CPU-bound ({cpu_isolates} Isolates)", "", "| workers | " + " | ".join(f"{c} calls/s" for c in commits) + " |",
          "|---:|" + "---:|" * len(commits)]
table = {}
for i, c in enumerate(commits):
    data = series(c, "cpu", "workers", lambda p: p["ops_per_second"])
    plot(ax, data, c, linestyle=styles[i % 4])
    table[c] = dict(zip(data[0], data[1]))
workers = keys("cpu", "workers")
for w in workers:
    cells = []
    for c in commits:
        value = table[c].get(w)
        one = table[c].get(workers[0])
        cells.append(f"{value:,.0f} ({value / one:.1f}×)" if value else "")
    lines.append(f"| {w} | " + " | ".join(cells) + " |")
finish(fig, ax, "cpu-scaling.svg", f"{cpu_isolates} CPU-bound Isolates", "worker threads", "calls / s")

# 2. No-op calls: throughput against workers at each depth.
fig, ax = plt.subplots(figsize=(7, 4.5))
lines += ["", f"## No-op calls ({echo_isolates} Isolates), calls/s (p99)", ""]
for wait in ("block", "spin"):
    if not any(counts[(c, wait)] for c in commits):
        continue
    lines += [f"Host {wait}s:", "", "| in flight | commit | " + " | ".join(f"{w} w" for w in workers) + " |",
              "|---:|---|" + "---:|" * len(workers)]
    for depth in keys("echo", "in_flight"):
        for i, c in enumerate(commits):
            data = series(c, "echo", "workers", lambda p: p["ops_per_second"], wait, lambda p: p["in_flight"] == depth)
            p99 = series(c, "echo", "workers", lambda p: p["p99_ms"], wait, lambda p: p["in_flight"] == depth)
            if not data[0]:
                continue
            if wait == "block" and depth in (1, 64):
                plot(ax, data, f"{c}, {depth} in flight", linestyle=styles[i % 4])
            cells = [(f"{v / 1000:,.0f}k" if v >= 10_000 else f"{v / 1000:.1f}k") + f" ({l:.2f} ms)"
                     for v, l in zip(data[1], p99[1])]
            lines.append(f"| {depth} | {c} | " + " | ".join(cells) + " |")
    lines.append("")
ax.set_yscale("log")
finish(fig, ax, "echo-throughput.svg", f"No-op calls over {echo_isolates} Isolates, host blocks", "worker threads", "calls / s (log)")

# 3. Timers.
lines += [f"## Timers ({fixed_workers} workers, {period} ms period)", "",
          "| Isolates | commit | mean late | max late | ticks lost | cores busy |", "|---:|---|---:|---:|---:|---:|"]
fig, (left, right) = plt.subplots(1, 2, figsize=(8, 3.6))
isolates = keys("timers", "isolates")
width = 0.8 / len(commits)
for i, c in enumerate(commits):
    late, busy = [], []
    for n in isolates:
        group = [p for p in points(c, "timers") if p["isolates"] == n]
        mean_late = statistics.median(p["mean_late_ms"] for p in group)
        max_late = statistics.median(p["max_late_ms"] for p in group)
        lost = statistics.median(1 - p["ticks"] / p["ticks_expected"] for p in group)
        cores = statistics.median(p["process_cores"] for p in group)
        late.append(mean_late)
        busy.append(cores)
        lines.append(f"| {n} | {c} | {mean_late:.2f} ms | {max_late:.2f} ms | {lost:.0%} | {cores:.2f} |")
    offsets = [j + (i - (len(commits) - 1) / 2) * width for j in range(len(isolates))]
    left.bar(offsets, late, width, label=c)
    right.bar(offsets, busy, width, label=c)
for axis, label in ((left, "mean wakeup lateness (ms)"), (right, "cores busy while otherwise idle")):
    axis.set_xticks(range(len(isolates)), [str(n) for n in isolates])
    axis.set_xlabel("Isolates, each waking every 10 ms")
    axis.set_ylabel(label)
    axis.grid(alpha=0.3, axis="y")
    axis.legend(fontsize=7)
fig.suptitle(f"Timer wakeups, {fixed_workers} workers", fontsize=11)
fig.text(0.99, 0.01, provenance + " · median", ha="right", fontsize=6, color="gray")
fig.tight_layout(rect=(0, 0.03, 1, 1))
fig.savefig(out_dir / "timers.svg")
plt.close(fig)

# 4. Ping-pong.
fig, ax = plt.subplots(figsize=(6, 4))
lines += ["", f"## Cross-Isolate ping-pong ({fixed_workers} workers), round trips/s (cores busy)", "",
          "| pairs | " + " | ".join(commits) + " |", "|---:|" + "---:|" * len(commits)]
table = {}
for i, c in enumerate(commits):
    data = series(c, "ping", "pairs", lambda p: p["round_trips_per_second"])
    cores = series(c, "ping", "pairs", lambda p: p["process_cores"])
    plot(ax, data, c, linestyle=styles[i % 4])
    table[c] = {n: (r, k) for n, r, k in zip(data[0], data[1], cores[1])}
for n in keys("ping", "pairs"):
    lines.append(f"| {n} | " + " | ".join(f"{table[c][n][0]:,.0f} ({table[c][n][1]:.1f})" for c in commits) + " |")
finish(fig, ax, "ping-scaling.svg", f"Cross-Isolate ping-pong, {fixed_workers} workers", "Isolate pairs", "round trips / s")

(out_dir / "SUMMARY.md").write_text("\n".join(lines) + "\n")
print("\n".join(lines))
