# RFD0002 - Event-driven scheduling

- Feature Name: `event-driven-scheduling`
- Status: Phase 1 implemented
- Author: Leandro Ostera
- Start Date: 2026-11-27
- Updated: 2026-11-27

## Summary

Nothing in an Engine polls. A host blocked on a call sleeps until the call
completes. A worker with nothing to run sleeps until it is given work or until
the next deadline that is due. Work goes to one chosen worker instead of to a
shared condition variable. A world that wakes another world hands it to its own
worker, so Isolates that talk to each other share a core instead of bouncing
between cores. The Isolate stays the unit of single-threaded execution, as
RFD0001 set out. This RFD changes only how workers find work and how threads
wake.

## Motivation

The scheduler benchmark (`bench/scheduler`, baseline `0f894fcc`) shows that
CPU-bound Isolates already spread over the cores: 9.4× on 12 workers. Every
other kind of work gets worse as cores are added, because of three polling
loops and one contended wakeup:

| | `0f894fcc` | cause |
|---|---:|---|
| No-op call, 1 in flight, host blocks | 1.6 ms | `Call::wait_until` sleeps 1 ms between polls (`wait_tick`) |
| No-op calls, 64 in flight, 2 → 12 workers | 516k → 126k/s | every schedule signals the shared `wake` condition under the Engine mutex |
| 1000 Isolates ticking every 10 ms | 1.17 ms late, 5.3 cores idle | timed worlds are all rescanned every 1 ms |
| Ping-pong, 8 pairs vs 1 | 0.9× | each message wakes a different worker through the shared queue |

midgard runs many small Isolates that mostly wait on timers, calls and each
other. That is exactly the work that suffers.

## Goals

The targets come from the benchmark README and are measured by it:

- A blocking host sees a no-op call complete in ≤ 50 µs at p50.
- 64 no-op calls in flight reach ≥ 500k/s on 12 workers, and throughput never
  drops as workers are added.
- 1000 Isolates ticking every 10 ms are ≤ 0.2 ms late on average, and keep
  ≤ 1 core busy.
- 8 ping-pong pairs do ≥ 4× the round trips of one pair.
- CPU-bound Isolates keep ≥ 9× on 12 workers.
- No behaviour change: the same results, limits, virtual time and shutdown.

## Non-goals

- Running processes of one Isolate in parallel (still RFD0001's non-goal).
- Lock-free queues. Contention is measured first. A lock-free deque is a
  later step only if a per-worker mutex shows up in profiles.
- Changing the C++ API. `wait_until` keeps its signature and meaning.

## Guide-level explanation

A host sees no new API. `Call::wait_until` and `Reclamation::wait_until`
return as soon as the call or the stop finishes, instead of up to a
millisecond later.

Inside the Engine, each worker has its own condition variable and, from phase
2 on, its own run queue. A worker that runs out of work parks itself on an
idle stack. Whoever makes a world runnable wakes exactly one parked worker,
and only when no other wakeup is already on its way. A worker that wakes a
world while running another, say by sending it a message, keeps it in a
`next` slot and runs it as soon as its current world yields. Its timer
deadlines sit in one heap ordered by time. A single worker sleeps until the
earliest deadline, and every other parked worker sleeps without a timeout.

## Reference-level explanation

### Phase 1: no polling, targeted wakeups

**Host waits.** Each world gets a `settled` condition variable, paired with
the world lock: the world mutex, or the Engine mutex when serial. A call
completing, or the world reaching `RECLAIMED`, broadcasts it, but only while
a host is waiting (`host_sleepers` is above zero). New C functions block:

```c
/* Waits up to timeout_ns (UINT64_MAX: forever) for the call to settle. Returns
 * its status, as beam_call_poll does, or BEAM_WORLD_PENDING on timeout. */
BeamWorldStatus beam_call_wait(BeamCall *, uint64_t timeout_ns, BeamBytesView *);
BeamWorldStatus beam_reclamation_wait(BeamReclamation *, uint64_t timeout_ns);
```

The C++ `wait_until` turns its deadline into a timeout on its own clock, and
loops if a spurious wakeup returns early. While a host waits it releases the
world lock and clears `control_borrow`, so a worker can run the world.
Inside a host freeze, where nothing runs, the wait returns at once.

**Deadlines.** When a worker gives a world back and the world has nothing
runnable, the worker computes the world's `wake_at` under its lock. That's the
earliest world timer or waiting receive deadline on `CLOCK_MONOTONIC`. The
world then goes into `engine->timed`, a binary min-heap of worlds by
`wake_at`, under the Engine mutex. Each world records its heap index, so
unlinking a world removes it in O(log n). The heap's capacity grows when a
world is created, never while scheduling, so scheduling cannot fail to
allocate.

Virtual time doesn't follow the real clock:

- A world with manual virtual time is simply idle. `advance_time` already
  schedules it.
- An auto-advance world waits in a FIFO of its own. Its head is released only
  when no world is ready, queued in a `next` slot or running. Each release
  frees one world at a time, so time still moves only while the whole Engine
  is idle, exactly as before.

**Timekeeper.** A worker that parks while the heap is non-empty, and finds no
other timekeeper, becomes the timekeeper. It sleeps until the heap's top
`wake_at` plus a 100 µs slack, then releases every world due by then, so a
burst of deadlines costs one wakeup. Linux applies the same slack to any
sleep by default. Inserting a deadline earlier than the timekeeper's wakes
the timekeeper. Without a timekeeper, it wakes an idle worker to become one.
A worker between worlds also releases due worlds itself when the heap's top
is due. It only reads the clock while the heap is non-empty. Raw component
tasks, which belong to no world, keep their per-task scan; only tests use
them.

On Linux the timekeeper waits on its condition variable, set to
`CLOCK_MONOTONIC` with `pthread_condattr_setclock`. Darwin coalesces every
ordinary timed wait (condition variables, `nanosleep`, `mach_wait_until`,
plain `kevent` timeouts), and at any QoS. In Low Power Mode a 10 ms sleep
woke 3 ms late on average and up to 5 ms late. So on Darwin the timekeeper
sleeps in `kevent` on an Engine-owned kqueue instead. A one-shot
`EVFILT_TIMER` with `NOTE_CRITICAL` fires within tens of microseconds, and an
`EVFILT_USER` event wakes it early. That event stays pending until consumed,
so a wakeup posted before the timekeeper sleeps is never lost.

**Targeted wakeups.** Each worker has a `BeamWorker` record with a condition
variable, its idle link and its `next` slot. Parked workers form a LIFO stack,
so the warmest one wakes first, as V8's worker pool does. Making a world ready
from outside a worker, for example a host call, pushes it onto the shared
ready queue. It wakes the top parked worker, unless a wakeup is already in
flight (`engine->waking`). The woken worker clears `waking` once it takes a
world, and wakes the next parked worker if more work is queued. So a burst
ramps up one worker at a time, and no syscall is made for a worker that is
already awake.

**Spinning.** Before parking, one worker at a time spins for up to 10 µs
without the Engine mutex. It watches `work_hint`, an atomic counter bumped
whenever work is queued. While it spins, nobody pays for a wakeup: a host
that submits its next call within microseconds hands it straight to the
spinner, as OTP's schedulers do. After the spin, the worker checks the hint
again under the mutex. Work queued just as the spin ended saw a spinner and
woke nobody, so it must not be missed. Measured, a second spinner and longer
spins cost more idle CPU than they saved. Turning spinning off made timers
cost more, since each burst then paid for wakeups instead.

**Host control first.** A world that a host is waiting to lock ends its
quantum early (`host_waiting`, as RFD0001 set out). Mutexes aren't fair, so
a worker that put the world back and immediately took it again would win
against the host every time. A worker doesn't lock a world while
`host_waiting` is set. The host holds the world only for one operation.

**Handoff.** When a worker makes another world ready (a message, a bound
send, a spawn result), that world goes into the worker's own `next` slot, and
the slot's previous occupant moves to the shared queue. The worker runs `next`
before the shared queue. A world in `next` waits at most one quantum (16
slices of 1024 reductions) behind the world that woke it. To keep two chatty
worlds from starving the shared queue, a worker takes `next` at most 8 times
in a row while the shared queue is non-empty. Unlinking a world clears any
`next` slot that holds it.

### Phase 2: per-worker run queues

Phase 1 keeps one Engine mutex for all scheduling state, and phase 2 is gated
on phase 1's measurements. If the Engine mutex is still the bottleneck, each
worker gets its own queue under its own mutex, like OTP's run queues:

- Host-made work goes to the queue of the world's last worker, or round-robin.
- An idle worker steals half of the longest queue it finds, and parks only
  after a steal attempt over every queue fails.
- `running` and `freezes` become atomics. A worker checks `freezes` before
  taking any world, and a freeze waits for `running` to drain as before.

### Compatibility

The public API is unchanged. Serial mode (one worker) behaves as before: the
Engine mutex is every world lock, `settled` pairs with it, and the handoff
slot is the only worker's own. Lock order stays world, then inbox, then
Engine.

## Testing

- The existing suite, which covers results, limits, virtual time, bindings and
  shutdown, under dbg and TSan.
- New tests:
  - `wait_until` returns within 1 ms of a completion on another worker.
  - A timer fires within 1 ms of its deadline with the Engine otherwise idle.
  - An auto-advance virtual world still advances only while the Engine is idle.
- `bench/scheduler` before and after each step, against the goals above.

## Rollout

1. Host waits (`beam_call_wait`, `beam_reclamation_wait`, `settled`).
2. Per-worker condition variables, the idle stack, spinning and the handoff
   slot, plus the deadline heap and the timekeeper, replacing the 1 ms poll.
   They landed together, because the timekeeper sleeps on its worker's
   condition variable.
3. Measure. Phase 2 only if the Engine mutex still limits the goals.

Each step is its own commit, with its benchmark numbers in the message.

## Prior art

- **workerd** wakes the waiting thread when it fulfills a promise across
  threads (`kj::Executor`, `newPromiseAndCrossThreadFulfiller()` in
  `io/async-lock-scheduler.h`). Its timers are `kj::Timer` deadlines that the
  event loop sleeps until (`TimerChannel::atTime`). It never polls.
- **workerd** runs a nanoservice's callee "in the same thread and process"
  (README), which inspires the handoff slot.
- **V8**'s `DefaultForegroundTaskRunner` keeps delayed tasks in a priority
  queue and waits until the earliest (`WaitForTaskLocked`). Its worker pool
  gives each thread its own condition variable and wakes the most recently
  idle one (`idle_threads_.back()->Notify()`), in
  `src/libplatform/default-worker-threads-task-runner.cc` at 15.8.62.5.
- **Go**'s scheduler has a `runnext` slot that a goroutine's waker fills and
  that shares the time slice. It keeps one "spinning" thread at a time, which
  is the basis for `waking`.
- **OTP** gives each scheduler its own run queue, plus work stealing and
  periodic balancing (`erl_process.c`: `try_steal_task`, `check_balance`).
  That's the model for phase 2.

## Drawbacks

- More scheduler state, and one more condition variable per world and per
  worker.
- The handoff slot can delay a woken world by up to one quantum when its waker
  keeps running.

## Alternatives

- **Shorter polls.** These cut latency but burn more idle CPU, which is the
  opposite of the goal.
- **Phase 2 straight away.** It's more change than the measurements justify
  yet. Phase 1 may meet the goals alone.

## Unresolved questions

- Whether a parked worker should spin briefly before sleeping, as OTP's do,
  to avoid a syscall for back-to-back work.
