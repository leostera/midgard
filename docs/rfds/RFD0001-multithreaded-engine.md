# RFD0001 - Multithreaded Engine

- Feature Name: `multithreaded-engine`
- Status: Draft
- Author: Leandro Ostera
- Start Date: 2026-11-27
- Updated: 2026-11-27

## Summary

An Engine runs its Isolates on a pool of worker threads, one per online CPU by
default, instead of on a single worker. Every Isolate stays single-threaded:
at most one thread executes it at a time, and all of its state is guarded by a
lock of its own. So the interpreter, heaps, atoms, code, registry, timers and
budgets keep their current single-threaded code, and parallelism comes from
running different Isolates at once. Messages between Isolates move through a
per-Isolate inbox, since a sender can no longer touch its target directly.

## Motivation

Today one Engine has one lazily started worker (`libbeam/core/executor.c`,
`worker_main`). It holds the Engine mutex while it runs a slice of any task of
any Isolate, so an Engine uses one core no matter how many Isolates it hosts.
A host can run several Engines to use more cores, but Isolates in different
Engines share nothing, and bindings between Isolates (`Isolate::bind`) only
work inside one Engine. A server with many Isolates that talk to each other is
therefore stuck on one core.

Isolates are already shaped for parallelism. Each has its own allocation
domain (`lb_alloc_scope_init` only borrows the parent's system allocator),
code space, atom table, PID table, registry, timers and work budgets. There
are no mutable static globals in `libbeam/core`. What they share is small: the
Engine's task list, world list, allocation domain, reference and unique-integer
counters, and the worker's wake condition.

## Goals

- An Engine executes different Isolates in parallel on several threads.
- Multithreaded by default; `worker_threads = 1` keeps today's serial behavior.
- No change to what a single Isolate observes: its scheduling order, virtual
  time, limits, cancellation and reclamation semantics stay the same.
- Bindings between Isolates keep their contract: data-only messages, badarg
  for an unregistered or stopped target, the receiver pays.
- Every existing test passes at the default thread count, and the suite runs
  clean under ThreadSanitizer.

## Non-goals

- Running one Isolate on several threads at once (processes of one Isolate in
  parallel). That needs per-process locking throughout the interpreter.
- A multithreaded host control API. Handles stay owned by the thread that
  created the Engine.
- Work stealing between workers beyond a shared ready queue, NUMA placement,
  or thread pinning.
- PIDs or references crossing Isolates.

## Guide-level explanation

Nothing changes for a host that creates an Engine and Isolates, except that
Isolates now run in parallel:

```cpp
auto engine = std::get<libbeam::Engine>(libbeam::Engine::create()); // one worker per CPU

libbeam::EngineOptions options;
options.worker_threads = 1; // today's serial behavior
auto serial = std::get<libbeam::Engine>(libbeam::Engine::create({}, options));
```

Think of an Engine as a small scheduler. Each Isolate is a unit of work that
is either idle, ready, or running on exactly one worker. A worker takes a
ready Isolate, runs its processes for a bounded quantum, and gives it back:
ready again if it still has work, idle otherwise. A host call, a timer, or a
message from another Isolate makes an idle Isolate ready.

Within an Isolate nothing is concurrent, so guest code, BIFs and the runtime
behave as before. Across Isolates, ordering is no longer serialized: two
Isolates' slices may interleave in any order, or run at the same time.
Messages between two given processes, including across a binding, keep their
send order.

A send to a bound name puts the message in the target's inbox and returns. The
target copies it into its own memory the next time it runs. If the name has no
registered process at the moment of the send, or the target has stopped, the
send raises badarg, as today. A process that unregisters or dies after that
check simply never receives the message, as on the BEAM.

## Reference-level explanation

### Ownership and locks

| State | Guarded by |
| --- | --- |
| Everything inside a world: code space, processes, heaps, atoms, PIDs, registry, timers, budgets, calls, phase, its allocation domain, its task list | the world lock |
| Engine world list, ready queue, sleeping-world set, Engine allocation domain, worker lifecycle, raw component tasks | the Engine lock |
| A world's inbox and the registered state of its exposed names | the world's inbox lock |
| Reference and unique-integer counters | atomics |

A worker executes a world only while holding its world lock. The host control
thread takes the world lock for every operation on a world, so host control and
execution of one world are still serialized; host operations on different
worlds, and execution of other worlds, proceed in parallel.

Lock order is **world, then Engine; world, then inbox**. No code holds two
world locks except host operations that relate two worlds (`bind`), which run
on the single control thread and take both in address order; workers never
hold more than one, so they can't deadlock with it. The Engine lock and an
inbox lock are never held together.

`control_borrow`, today an Engine flag meaning "the host holds the Engine
mutex", becomes a per-world flag meaning "the host holds this world's lock".
The assertions that use it keep their meaning.

### Scheduling

Each world keeps its own task list and round-robin cursor (today they live on
the Engine). The Engine keeps a FIFO of ready worlds; a world is in it at most
once (`world->queued`).

A worker loop:

1. Pop a ready world under the Engine lock; if none, sleep on the Engine's
   condition until the earliest deadline of a sleeping world, or a signal.
2. Take the world lock. Drain its inbox. Retire it if it is stopping. Run up
   to `Q` slices of its runnable tasks in round-robin order, as today's loop
   does across all tasks.
3. Decide its next state: ready if a task is still runnable or its inbox is
   non-empty; sleeping until its earliest timer or receive deadline; or idle.
   Auto-advancing virtual-time worlds advance to their own next deadline when
   they have nothing runnable, as today, considering only their own work.
4. Release the world lock, then record that state under the Engine lock.

Anything that makes work for a world (host admission, spawn, a cross-world
message, a host `advance_time`, stop) marks it ready and signals one worker.
The scheduling order inside a world doesn't depend on the number of workers,
so a single Isolate runs the same way with one worker or many.

### Engine-wide state

- References and unique integers come from atomic counters, keeping them
  unique across the Engine without a lock.
- Engine-domain allocations (world records, calls, reclamations, bindings)
  take the Engine lock briefly. A worker completing a call whose handle was
  dropped already does this today.
- A custom `LbSystemAllocator` may now be called from several threads at once
  and must be thread-safe; the default (`malloc`) is.
- Raw component tasks (`lb_task_create_binary`, used by core tests) belong to
  no world, and their code spaces allocate from the Engine domain. They run
  under the Engine lock, serialized with each other as today.

### Messages between Isolates

A send to a bound name runs in the sender's world:

1. Under the target's inbox lock, check the target accepts messages and has a
   process registered under the exposed name; otherwise raise badarg.
2. Encode the term (data only, as today) and append the bytes to the inbox,
   unless the inbox already holds its byte cap, in which case the message is
   dropped: the receiver is overloaded, and the sender is not failed.
3. Mark the target ready.

The target drains its inbox when it next runs, under its own lock: it looks up
the exposed name again, creates a delivery budget, decodes into a message of
its namespace and publishes it, exactly as `deliver_bound` does today. Inbox
bytes are held outside both worlds' accounted memory, bounded by the cap
(1 MiB, the same as a world's call queue), and are freed at drain or when the
target stops. The registry keeps the "registered" flag of exposed names
current under the inbox lock, so step 1 never needs the target's world lock.

### Shutdown and reclamation

Stop closes admission under the world lock and marks the world ready, so a
worker retires it. `Engine::shutdown` stops and joins every worker. A world is
only freed under the Engine lock after reclamation, when no worker holds it
and it is in no queue.

### Compatibility

- The C++ API gains `EngineOptions` and an `Engine::create` overload; existing
  calls get the default thread count. The C API gains
  `lb_engine_create_with_options`.
- Hosts relying on one Isolate's work never overlapping another's must ask for
  `worker_threads = 1`.
- No change to the port protocol or the Elixir binding beyond what the C++ API
  exposes.

## Testing

- The existing suite at the default thread count, and at one worker.
- Parallelism: N CPU-bound Isolates finish in about the time of one.
- Ping-pong across bindings between Isolates on different workers, with
  message order checked; stopping a target mid-stream.
- Stop and reclaim while other Isolates run; Engine shutdown with busy
  workers.
- The whole suite under ThreadSanitizer (`bazel test --config=tsan`).

## Rollout

1. Move task lists and cursors into worlds, with a ready queue and one worker.
   Behavior is unchanged.
2. Deliver cross-world messages through inboxes, still on one worker.
3. Add world locks, atomics, and N workers; make it the default; add the
   ThreadSanitizer configuration and the parallel tests.

Each step keeps the suite green.

## Drawbacks

- Cross-Isolate interleavings become nondeterministic. Tests that need a fixed
  global order must use one worker.
- Lock-order discipline is a new invariant for every contributor touching the
  executor, worlds or bindings.
- Messages to a bound name are no longer visible in the target the instant
  the send returns.

## Alternatives

- **Many Engines, one thread each.** Works today, but Isolates in different
  Engines can't bind to each other, and placement is the host's problem.
  Bindings across Engines would need the same inbox, so it isn't simpler.
- **One lock per process.** True parallelism inside an Isolate, at the cost
  of auditing every runtime path. Isolates are the unit of isolation and
  scale, so they are the natural unit of parallelism first.
- **Do nothing.** An Engine stays on one core.

## Unresolved questions

- The quantum `Q` and whether a world should yield after a fixed number of
  reductions rather than slices.
- Whether auto-advancing virtual time should wait until no other world could
  send to it, which would restore cross-world determinism for tests.
