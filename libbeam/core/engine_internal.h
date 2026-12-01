/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Shared implementation catalog; private mutable exports remain in code spaces.
 */
#ifndef LIBBEAM_CORE_ENGINE_INTERNAL_H
#define LIBBEAM_CORE_ENGINE_INTERNAL_H
#include "engine.h"
#include "term.h"
#include "platform.h"
typedef struct BeamTask BeamTask;
typedef struct BeamWorld BeamWorld;

typedef Uint BeamInstr;
typedef struct BeamProcess BeamProcess;
typedef Eterm (*BeamBifFn)(BeamProcess *,Eterm *,const BeamInstr *);
typedef enum { BIF_KIND_REGULAR, BIF_KIND_HEAVY, BIF_KIND_GUARD } BifKind;
typedef struct { Eterm module,name; int arity; BeamBifFn f; BifKind kind; } BifEntry;
#define BEAM_BIF_LISTS_REVERSE_2 (BIF_SIZE+57u)
#define BEAM_NATIVE_COUNT 279 /* 247 local implementations, 31 denials, one compatibility exception */
#define BEAM_NATIVE_EXTENSION_COUNT 58u
typedef struct { Uint low,high; int exhausted; } BeamUniqueSequence;
/* Short critical sections on Engine state. Reentrant per thread: a thread that
 * already holds the mutex (a host freeze, a serial worker, a raw task) passes. */
typedef struct { BeamEngine *previous; int locked; } BeamEngineLock;
/* One worker thread and its run queue (RFD0002 phase 2). `lock` guards the
 * queue: a FIFO of ready worlds and the handoff slot. The parking fields are
 * under the Engine's idle mutex. */
typedef struct BeamWorker {
    BeamEngine *engine;
    BeamThread thread;
    unsigned index;
    BeamMutex lock;
    BeamWorld *ready, *ready_tail; /* worlds to run here, oldest first */
    size_t ready_len;  /* atomic: stealers and parkers read it without `lock` */
    BeamWorld *next;   /* handoff slot: a world this worker woke, run before its FIFO */
    unsigned streak;   /* handoffs taken in a row while the FIFO waited */
    /* Worlds this worker gave back to wait on a real deadline: a min-heap by
     * wake_at, under `lock`. Its capacity covers every world (reserved at
     * creation), so scheduling never allocates. `next_deadline` (atomic) is
     * its earliest wake_at, for the timekeeper and for parkers. */
    BeamWorld **timed;
    size_t timed_count, timed_capacity;
    uint64_t next_deadline;
    int busy;          /* atomic: taking or running a world; a freeze waits for it */
    int spinning;      /* this thread counts in engine->spinning */
    /* Under the idle mutex. */
    BeamWaiter waiter; /* where it sleeps: precise deadlines, no lost wake (RFD0003) */
    struct BeamWorker *idle_next; /* on the idle stack while parked */
    int parked;    /* asleep: on the idle stack, or as the timekeeper */
    int woken;     /* unparked by a waker: it now counts as spinning */
    int kicked;    /* told to look again (an earlier deadline, shutdown) */
} BeamWorker;
struct BeamEngine {
    BeamAllocDomain *domain;
    BeamResourceLimits limits;
    Eterm empty_tuple[2]; /* immutable after construction; native read-ahead word */
    const BifEntry *bifs; /* immutable catalog, owned until shutdown */
    BeamNumericLocale numeric_locale; /* Engine-owned C numeric locale for exact text parsing */
    unsigned native_ids[BEAM_NATIVE_COUNT];
    size_t spaces; /* atomic: code spaces are created and destroyed under world locks */
    /* Like references, uniqueness spans the shared runtime Engine. Separate
     * ordinary/monotonic streams; positive changes the offset, not the stream.
     * Guarded by the Engine mutex. */
    BeamUniqueSequence unique_sequences[2];
    int owner_live, closed;
    /* The Engine mutex guards the world list, the virtual FIFO, the Engine
     * allocation domain, raw component tasks and worker lifecycle. Run queues
     * and deadline heaps are per worker (BeamWorker). Each
     * world has its own lock for everything inside it; see world_internal.h.
     * With one worker (serial) every world lock is this mutex, so the Engine
     * runs exactly one thing at a time, as it always used to. */
    BeamMutex mutex;
    BeamCond wake;  /* workers wait here while a host freeze lasts */
    BeamCond quiet; /* a host freeze waits here for running worlds to stop */
    BeamWorker *workers;
    unsigned worker_count, workers_started;
    int sync_ready, worker_started, worker_stop, control_borrow, serial;
    /* Parked workers, under `idle_lock`: a LIFO stack, so the warmest wakes
     * first, and the timekeeper while it sleeps. `idle_count` counts both and
     * is read without the lock, so queueing work costs one load when nobody
     * sleeps. `spinning` counts workers looking for work: while one does,
     * nobody wakes another (RFD0002 phase 2, after Go's scheduler). */
    BeamMutex idle_lock;
    BeamWorker *idle;
    unsigned idle_count, spinning;
    /* Atomic: bumped by the rare events that bring work outside any run queue
     * (raw tasks, a freeze ending, virtual time, shutdown) for spinners to see. */
    unsigned work_hint;
    /* Atomic: worlds queued or running. Virtual time moves only at zero (or
     * one, the world asking). It changes when a world starts or stops needing
     * a worker, never when one moves between queues. */
    size_t active;
    unsigned next_home; /* atomic: round-robin queue for a world with no home */
    /* The one parked worker sleeping until the earliest deadline over every
     * worker's heap, plus slack, and that time. Written atomically under
     * `idle_lock`, so parkers can read both without it. UINT64_MAX: none. */
    BeamWorker *timekeeper;
    uint64_t timekeeper_until;
    size_t freezes;  /* atomic, changed under this mutex: workers take no new world */
    BeamEngineLock freeze; /* the host's hold during beam_engine_enter */
    BeamTask *tasks, *cursor; /* raw component tasks that belong to no world */
    size_t raw_tasks; /* atomic: how many, so an idle worker skips this mutex without any */
    BeamWorld *worlds;
    size_t timed_reserved; /* worlds each worker's deadline heap has room for */
    /* Auto-advance virtual worlds waiting for the Engine to go idle, FIFO.
     * `virtual_count` (atomic) counts its entries. */
    BeamWorld *virtual_head, *virtual_tail;
    size_t virtual_count;
    /* RFD0004: the host's settled callback, fixed at creation, and an atomic
     * flag. A worker sets it under the lock that publishes a settled call or
     * reclamation, and clears it, calling the callback, once it lets go of
     * that lock. Whichever worker clears it calls the callback. */
    void (*settled)(void *);
    void *settled_context;
    int settled_pending;
};
/* On a worker, under the lock that published it: a call settled or a world
 * was reclaimed. */
void beam_engine_mark_settled(BeamEngine *);
/* On a worker holding no libbeam lock: call the host's settled callback if
 * anything has settled since it last ran. */
void beam_engine_notify_settled(BeamEngine *);
/* Engine mutex held. Reserve or return one world's place in the deadline heap. */
int beam_engine_reserve_world_locked(BeamEngine *);
void beam_engine_unreserve_world_locked(BeamEngine *);
BeamEngineStatus beam_executor_init(BeamEngine *,unsigned worker_threads);
#if defined(BEAM_HOST_DRIVEN)
/* World or Engine lock held by a waiting host: run one step of the Engine's
 * only worker on this thread. Returns whether anything ran. */
int beam_executor_run_inline(BeamEngine *);
#endif
/* The earliest real-time deadline any world waits on (beam_monotonic_ns), or
 * UINT64_MAX when none does. Lock-free: a racing wait may publish an earlier one. */
uint64_t beam_executor_next_deadline(BeamEngine *);
void beam_executor_shutdown(BeamEngine *); /* no tasks; caller does not hold mutex */
/* Inspect under the mutex (or before a worker exists). Dispose only on host
 * control after unlock, once no remaining child can mutate the ownership graph. */
int beam_engine_is_detached(const BeamEngine *);
void beam_engine_release_detached(BeamEngine *);
/* Publication follows complete construction. Release follows physical child
 * destruction, never logical stop. Caller obeys serialized/no-reentry contract. */
void beam_engine_space_published(BeamEngine *);
void beam_engine_space_released(BeamEngine *);
BeamEngineLock beam_engine_lock(BeamEngine *);
void beam_engine_unlock(BeamEngine *,BeamEngineLock);
int beam_engine_held(const BeamEngine *);
#endif
