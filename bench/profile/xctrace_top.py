"""Summarize an xctrace Time Profiler export: self and inclusive time by function.

On macOS, record, symbolicate (or Bazel binaries show bare addresses), export:

    xcrun xctrace record --template 'Time Profiler' --output T.trace --launch -- BINARY ARGS...
    xcrun xctrace symbolicate --input T.trace --dsym BINARY
    xcrun xctrace export --input T.trace \
      --xpath '/trace-toc/run[@number="1"]/data/table[@schema="time-profile"]' > T.xml
    python3 bench/profile/xctrace_top.py T.xml [--thread-prefix NAME] [--top N] [--after-ms MS] [--focus FN]

Samples reference earlier elements by id, so every element with an id is
indexed before rows are read.
"""
import argparse
import collections
import xml.etree.ElementTree as ET

parser = argparse.ArgumentParser()
parser.add_argument("xml")
parser.add_argument("--top", type=int, default=30)
parser.add_argument("--thread-prefix", default="")
parser.add_argument("--after-ms", type=float, default=0, help="ignore samples before this trace time")
parser.add_argument("--focus", default="", help="also print callees under this function")
parser.add_argument("--callers", default="", help="also print the named call chains that reach this function")
parser.add_argument("--depth", type=int, default=4, help="named frames per --callers chain")
args = parser.parse_args()

root = ET.parse(args.xml).getroot()
by_id = {e.get("id"): e for e in root.iter() if e.get("id")}


def resolve(e):
    return by_id[e.get("ref")] if e is not None and e.get("ref") else e


self_time = collections.Counter()
cores = collections.Counter()
timeline = collections.Counter()
focus = collections.Counter()
chains = collections.Counter()
inclusive = collections.Counter()
threads = collections.Counter()
total = 0
for row in root.iter("row"):
    thread = resolve(row.find("thread"))
    name = thread.get("fmt", "") if thread is not None else ""
    if args.thread_prefix and not name.startswith(args.thread_prefix):
        continue
    state = resolve(row.find("thread-state"))
    if state is not None and state.get("fmt") not in (None, "Running"):
        continue
    weight = resolve(row.find("weight"))
    w = int(weight.text) if weight is not None and weight.text else 1
    when = resolve(row.find("sample-time"))
    ms = int(when.text) / 1e6 if when is not None else 0
    timeline[int(ms // 1000)] += 1
    if ms < args.after_ms:
        continue
    backtrace = resolve(row.find("backtrace"))
    if backtrace is None:
        backtrace = resolve(row.find("tagged-backtrace"))
    if backtrace is None:
        continue
    frames = [resolve(f).get("name", "?") for f in backtrace.findall("frame")]
    if not frames:
        continue
    total += w
    core = resolve(row.find("core"))
    cores["E" if core is not None and "E Core" in core.get("fmt", "") else "P"] += w
    if args.focus in frames:
        i = frames.index(args.focus)
        if i > 0:
            focus[frames[i - 1]] += w
    if args.callers in frames:
        above = [f for f in frames[frames.index(args.callers) + 1:] if not f.startswith("0x")]
        chains[" < ".join(above[: args.depth])] += w
    threads[name.split(" ")[0]] += w
    self_time[frames[0]] += w
    for f in set(frames):
        inclusive[f] += w

print(f"samples weight {total / 1e6:.1f} ms")
print("threads:", ", ".join(f"{t} {v * 100 / total:.0f}%" for t, v in threads.most_common(6)))
print("samples per second of trace:", dict(sorted(timeline.items())))
print("cores:", ", ".join(f"{k} {v * 100 / max(1, total):.0f}%" for k, v in cores.items()))
print("\nself")
for f, w in self_time.most_common(args.top):
    print(f"{w * 100 / total:6.2f}%  {f}")
print("\ninclusive")
for f, w in inclusive.most_common(args.top):
    print(f"{w * 100 / total:6.2f}%  {f}")

if args.focus:
    print(f"\ndirect callees of {args.focus}")
    for f, w in focus.most_common(args.top):
        print(f"{w * 100 / total:6.2f}%  {f}")

if args.callers:
    print(f"\ncall chains into {args.callers} (named frames, innermost first)")
    for f, w in chains.most_common(args.top):
        print(f"{w * 100 / total:6.2f}%  {f}")
