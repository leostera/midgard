/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Shared implementation catalog; private mutable exports remain in code spaces.
 */
#ifndef LIBBEAM_CORE_ENGINE_INTERNAL_H
#define LIBBEAM_CORE_ENGINE_INTERNAL_H
#include "engine.h"
#include "term.h"
#include <pthread.h>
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
/* One worker thread. It sleeps on its own condition variable, so whoever has
 * work wakes exactly one worker. Guarded by the Engine mutex. */
typedef struct BeamWorker {
    BeamEngine *engine;
    pthread_t thread;
    pthread_cond_t wake;
    struct BeamWorker *idle_next; /* on the idle stack while parked */
    BeamWorld *next;   /* handoff slot: a world this worker woke, run before the shared queue */
    unsigned streak;   /* handoffs taken in a row while the shared queue waited */
    int parked;        /* on the idle stack, waiting without a deadline */
    int signalled;     /* woken by wake_one: clears engine->waking when it resumes */
} BeamWorker;
struct BeamEngine {
    BeamAllocDomain *domain;
    BeamResourceLimits limits;
    Eterm empty_tuple[2]; /* immutable after construction; native read-ahead word */
    const BifEntry *bifs; /* immutable catalog, owned until shutdown */
    void *numeric_locale; /* Engine-owned C numeric locale for exact text parsing */
    unsigned native_ids[BEAM_NATIVE_COUNT];
    size_t spaces; /* atomic: code spaces are created and destroyed under world locks */
    /* Like references, uniqueness spans the shared runtime Engine. Separate
     * ordinary/monotonic streams; positive changes the offset, not the stream.
     * Guarded by the Engine mutex. */
    BeamUniqueSequence unique_sequences[2];
    int owner_live, closed;
    /* The Engine mutex guards the world list, the ready and timed queues, the
     * Engine allocation domain, raw component tasks and worker lifecycle. Each
     * world has its own lock for everything inside it; see world_internal.h.
     * With one worker (serial) every world lock is this mutex, so the Engine
     * runs exactly one thing at a time, as it always used to. */
    pthread_mutex_t mutex;
    pthread_cond_t wake;  /* workers wait here while a host freeze lasts */
    pthread_cond_t quiet; /* a host freeze waits here for running worlds to stop */
    BeamWorker *workers;
    unsigned worker_count, workers_started;
    int sync_ready, worker_started, worker_stop, control_borrow, serial;
    /* Parked workers, most recently parked first, and whether one of them has
     * been woken and not yet looked for work: then nobody wakes another. */
    BeamWorker *idle;
    int waking;
    /* Workers spinning for work before they park, like OTP's schedulers:
     * while one spins, nobody pays a wakeup. A spinner watches two atomics,
     * bumped and set under this mutex: work_hint changes whenever work is
     * queued, and next_deadline is the deadline heap's earliest wake_at. */
    unsigned spinning;
    unsigned work_hint;
    uint64_t next_deadline;
    /* The one worker sleeping until the earliest deadline, and that deadline.
     * On Darwin it sleeps in kevent on `timer_queue`: a NOTE_CRITICAL timer
     * fires within tens of microseconds, where every other wait there gets
     * milliseconds of coalescing slack. An EVFILT_USER event wakes it early. */
    BeamWorker *timekeeper;
    uint64_t timekeeper_until;
    int timer_queue;
    size_t running;  /* worlds a worker has taken and not yet given back */
    size_t slotted;  /* worlds waiting in a worker's handoff slot */
    size_t freezes;  /* pending beam_engine_enter: workers take no new world */
    BeamEngineLock freeze; /* the host's hold during beam_engine_enter */
    BeamTask *tasks, *cursor; /* raw component tasks that belong to no world */
    BeamWorld *worlds;
    BeamWorld *ready, *ready_tail; /* FIFO of worlds with runnable work */
    /* Worlds waiting only on a real deadline: a min-heap by wake_at. Its
     * capacity covers every world (reserved at creation), so scheduling never
     * allocates. */
    BeamWorld **timed;
    size_t timed_count, timed_capacity, timed_reserved;
    /* Auto-advance virtual worlds waiting for the Engine to go idle, FIFO. */
    BeamWorld *virtual_head, *virtual_tail;
};
/* Engine mutex held. Reserve or return one world's place in the deadline heap. */
int beam_engine_reserve_world_locked(BeamEngine *);
void beam_engine_unreserve_world_locked(BeamEngine *);
BeamEngineStatus beam_executor_init(BeamEngine *,unsigned worker_threads);
void beam_executor_shutdown(BeamEngine *); /* no tasks; caller does not hold mutex */
/* Inspect under the mutex (or before a worker exists). Dispose only on host
 * control after unlock, once no remaining child can mutate the ownership graph. */
int beam_engine_is_detached(const BeamEngine *);
void beam_engine_release_detached(BeamEngine *);
/* Publication follows complete construction. Release follows physical child
 * destruction, never logical stop. Caller obeys serialized/no-reentry contract. */
void beam_engine_space_published(BeamEngine *);
void beam_engine_space_released(BeamEngine *);
/* Condition variables whose timed waits run on CLOCK_MONOTONIC, the clock of
 * every world deadline. */
int beam_cond_init_monotonic(pthread_cond_t *);
/* Waits until deadline_ns on CLOCK_MONOTONIC, or forever at UINT64_MAX.
 * Returns 0 when signalled (or spuriously woken) and ETIMEDOUT at the deadline. */
int beam_cond_wait_until(pthread_cond_t *,pthread_mutex_t *,uint64_t deadline_ns);
/* CLOCK_MONOTONIC in nanoseconds; UINT64_MAX if the clock fails. */
uint64_t beam_monotonic_ns(void);
/* Saturating now + timeout_ns. */
uint64_t beam_deadline_after(uint64_t timeout_ns);
BeamEngineLock beam_engine_lock(BeamEngine *);
void beam_engine_unlock(BeamEngine *,BeamEngineLock);
int beam_engine_held(const BeamEngine *);
#endif
