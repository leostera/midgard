# RFD0001 - Multithreaded Engine

- Feature Name: `multithreaded-engine`
- Status: Implemented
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
domain (`beam_alloc_scope_init` only borrows the parent's system allocator),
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

A send to a bound name copies the message into the target's memory before it
returns when the target is idle, as it always did. When the target is running
on another worker, the send queues the encoded message in the target's inbox
and returns, and the target decodes it before it next runs. If the name has no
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
| Reference counter | the code space (references never leave a world) |
| Unique-integer sequences (they are data, so they cross worlds) | the Engine lock |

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

A worker loop (the world lock plays the role of V8's `v8::Locker`; see
Prior art):

1. Pop a ready world under the Engine lock; if none, sleep on the Engine's
   condition until the earliest deadline of a sleeping world, or a signal.
2. Take the world lock. Drain its inbox. Retire it if it is stopping. Run up
   to `Q` slices of its runnable tasks in round-robin order, as today's loop
   does across all tasks, ending early when host control is waiting for the
   world (`host_waiting`).
3. Decide its next state: ready if a task is still runnable or its inbox is
   non-empty; sleeping until its earliest timer or receive deadline; or idle.
   Auto-advancing virtual-time worlds advance to their own next deadline only
   when no other world is ready or running, as today's loop advances only when
   the whole Engine is idle; so tests across Isolates stay reproducible.
4. Release the world lock, then record that state under the Engine lock.

Anything that makes work for a world (host admission, spawn, a cross-world
message, a host `advance_time`, stop) marks it ready and signals one worker.
The scheduling order inside a world doesn't depend on the number of workers,
so a single Isolate runs the same way with one worker or many.

### Engine-wide state

- References can't leave a world, so each code space numbers its own: no lock,
  and a world's references no longer depend on what other worlds do. Unique
  integers are data and can cross a binding, so they stay Engine-wide, drawn
  under the Engine lock.
- Engine-domain allocations (world records, calls, reclamations, bindings)
  take the Engine lock briefly. A worker completing a call whose handle was
  dropped already does this today.
- With one worker the Engine is *serial*: every world lock is the Engine
  mutex, so exactly one thing runs at a time, as before. The default worker
  count is one per online CPU with the default allocator, and one with a
  custom `BeamSystemAllocator`, which then need not be thread-safe. Asking for
  more workers with a custom allocator requires a thread-safe one.
- Raw component tasks (`beam_task_create_binary`, used by core tests) belong to
  no world, and their code spaces allocate from the Engine domain. They run
  under the Engine lock, serialized with each other as today.

### Messages between Isolates

A send to a bound name runs in the sender's world:

1. Under the target's inbox lock, check the target accepts messages and has a
   process registered under the exposed name; otherwise raise badarg.
2. Encode the term (data only, as today) and append the bytes to the inbox,
   unless the inbox already holds its byte cap, in which case the message is
   dropped: the receiver is overloaded, and the sender is not failed.
3. Try the target's world lock without waiting. If it is free, the target is
   idle: decode now and mark it ready, so the message is in its memory when
   the send returns. Otherwise mark it ready, and it decodes on its next run.
   A trylock never waits, so holding two world locks here cannot deadlock.

Otherwise the target drains its inbox when it next runs, under its own lock: it looks up
the exposed name again, creates a delivery budget, decodes into a message of
its namespace and publishes it, exactly as `deliver_bound` does today. Inbox
bytes are held outside both worlds' accounted memory, bounded by the cap
(1 MiB, the same as a world's call queue), and are freed at drain or when the
target stops. A stopping world lets go of its inbox, so a stopped world keeps
only its control record; bindings to it keep the inbox until they go. The registry keeps the "registered" flag of exposed names
current under the inbox lock, so step 1 never needs the target's world lock.

### Shutdown and reclamation

Stop closes admission under the world lock and marks the world ready, so a
worker retires it. `Engine::shutdown` stops and joins every worker. A world is
only freed under the Engine lock after reclamation, when no worker holds it
and it is in no queue.

### Compatibility

- The C++ API gains `EngineOptions` and an `Engine::create` overload; existing
  calls get the default thread count. The C API gains
  `beam_engine_create_with_options`.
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
3. Add world locks and N workers; make it the default; add the
   ThreadSanitizer configuration and the parallel tests.

Each step keeps the suite green. In the event the three landed as one change,
because the lock discipline only holds once all of it is in place.

## Implementation notes

- A world's quantum is one slice (up to 1024 reductions) on a serial Engine,
  matching the old interleaving, and 16 slices with more workers, so a busy
  world doesn't bounce between cores every slice.
- `beam_engine_enter` is a *host freeze*: it waits until no world is running and
  keeps workers from taking one, so raw component code and tests can still
  inspect any state, as they did under the single mutex.
- The Engine mutex is reentrant per thread, so its short critical sections
  nest inside a freeze, a serial world lock or a raw task.
- `//libbeam:parallel_engine_test` checks parallelism, ordering across
  bindings, stopping a target mid-flood, host latency against a busy world,
  and the serial option. In a local dbg run, four CPU-bound Isolates took
  5.9 s on four workers, 18.1 s on one, and one alone took 4.5 s.
- `bazel test --config=tsan //libbeam/...` passes with no reports.
- Found while testing: `beam_alloc_domain_release` scans the domain's live blocks
  to reject unknown pointers, so freeing is linear in live blocks, and
  draining a mailbox of N queued messages is quadratic. Senders on other
  workers make long mailboxes more likely. Not changed here.

## Prior art: V8 and its embedders

V8 solved the same problem for JavaScript, and libbeam's Isolate is modelled
on V8's, so this design follows it closely. References below are to V8's
public API and to workerd, an embedder that runs many Isolates on a few
threads (`src/workerd/io/worker.c++`, `src/workerd/jsg/setup.h`,
`src/workerd/io/async-lock-scheduler.h`).

- **The Isolate is the unit of single-threaded execution.** A V8 Isolate runs
  on one thread at a time, but not a fixed one: any thread may enter it while
  it holds a `v8::Locker`. V8 runs no JavaScript on threads of its own; the
  embedder decides which thread runs which Isolate. The world lock here is
  that Locker, and the Engine's workers are the embedder's threads.
  Alternatively, Node's `worker_threads` gives each Isolate a dedicated OS
  thread, which is simpler but ties thread count to Isolate count; libbeam
  hosts thousands of Isolates, so it schedules M Isolates on N workers, as
  workerd does.
- **Fair turns instead of lock contention.** workerd queues threads that want
  the same Isolate in FIFO order (`AsyncLockQueue`) before they touch its real
  lock, so they never fight over it. Here the ready queue hands each world to
  exactly one worker, so workers never contend for a world; only host control
  can, and it is bounded below.
- **Work posted from other threads is drained under the lock.** workerd keeps a
  mutex-guarded queue, safe to push from any thread, that the next holder of
  the Isolate lock drains (`applyDeferredActions`); it double-buffers so items
  are processed outside the queue mutex. V8's general form is the per-Isolate
  foreground task runner (`Platform::GetForegroundTaskRunner`). The inbox is
  that queue: senders push under the inbox mutex, and the receiver swaps the
  list out and decodes it under its own lock.
- **Only interruption is lock-free.** `Isolate::TerminateExecution` and
  `RequestInterrupt` are the only Isolate calls that are safe without the lock;
  they set a flag the running thread checks at its next safe point. Likewise a
  host operation on a running world raises the world's `host_waiting` flag,
  and the worker ends its quantum at the next slice boundary, so host control
  waits at most one slice (1024 reductions) for a busy world.
- **Messages are serialized, not shared.** `postMessage` between Isolates goes
  through `v8::ValueSerializer`, as data crossing a binding goes through ETF.
  V8 can also transfer an `ArrayBuffer` without copying; sharing large binaries
  across Isolates by reference would be the equivalent, and is left for later.
- **What V8 has that libbeam doesn't need yet.** V8's platform also runs
  background jobs on its own worker threads: concurrent marking, sweeping and
  compilation for one Isolate while it runs. libbeam collects each process
  synchronously and has no JIT, so there is nothing to move off the Isolate's
  thread. Per-process collection of a large heap could later use the same
  workers as jobs.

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
- Whether a busy world elsewhere should hold back virtual-time auto-advance,
  as it does here; that keeps tests reproducible but couples unrelated Isolates.
- Timed worlds are re-polled each millisecond, as today. Sleeping until the
  earliest real deadline would save wakeups with many idle Isolates.
