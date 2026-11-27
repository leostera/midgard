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
typedef struct LbTask LbTask;
typedef struct LbWorld LbWorld;

typedef Uint BeamInstr;
typedef struct LbProcess LbProcess;
typedef Eterm (*LbBifFn)(LbProcess *,Eterm *,const BeamInstr *);
typedef enum { BIF_KIND_REGULAR, BIF_KIND_HEAVY, BIF_KIND_GUARD } BifKind;
typedef struct { Eterm module,name; int arity; LbBifFn f; BifKind kind; } BifEntry;
#define LB_BIF_LISTS_REVERSE_2 (BIF_SIZE+57u)
#define LB_NATIVE_COUNT 279 /* 247 local implementations, 31 denials, one compatibility exception */
#define LB_NATIVE_EXTENSION_COUNT 58u
typedef struct { Uint low,high; int exhausted; } LbUniqueSequence;
/* Short critical sections on Engine state. Reentrant per thread: a thread that
 * already holds the mutex (a host freeze, a serial worker, a raw task) passes. */
typedef struct { LbEngine *previous; int locked; } LbEngineLock;
struct LbEngine {
    LbAllocDomain *domain;
    LbResourceLimits limits;
    Eterm empty_tuple[2]; /* immutable after construction; native read-ahead word */
    const BifEntry *bifs; /* immutable catalog, owned until shutdown */
    void *numeric_locale; /* Engine-owned C numeric locale for exact text parsing */
    unsigned native_ids[LB_NATIVE_COUNT];
    size_t spaces; /* atomic: code spaces are created and destroyed under world locks */
    /* Like references, uniqueness spans the shared runtime Engine. Separate
     * ordinary/monotonic streams; positive changes the offset, not the stream.
     * Guarded by the Engine mutex. */
    LbUniqueSequence unique_sequences[2];
    int owner_live, closed;
    /* The Engine mutex guards the world list, the ready and timed queues, the
     * Engine allocation domain, raw component tasks and worker lifecycle. Each
     * world has its own lock for everything inside it; see world_internal.h.
     * With one worker (serial) every world lock is this mutex, so the Engine
     * runs exactly one thing at a time, as it always used to. */
    pthread_mutex_t mutex;
    pthread_cond_t wake;  /* workers wait here for ready worlds */
    pthread_cond_t quiet; /* a host freeze waits here for running worlds to stop */
    pthread_t *workers;
    unsigned worker_count, workers_started;
    int sync_ready, worker_started, worker_stop, control_borrow, serial, timekeeper;
    size_t running;  /* worlds a worker has taken and not yet given back */
    size_t freezes;  /* pending lb_engine_enter: workers take no new world */
    LbEngineLock freeze; /* the host's hold during lb_engine_enter */
    LbTask *tasks, *cursor; /* raw component tasks that belong to no world */
    LbWorld *worlds;
    LbWorld *ready, *ready_tail; /* FIFO of worlds with runnable work */
    LbWorld *timed; /* worlds waiting only on a deadline, polled each millisecond */
};
LbEngineStatus lb_executor_init(LbEngine *,unsigned worker_threads);
void lb_executor_shutdown(LbEngine *); /* no tasks; caller does not hold mutex */
/* Inspect under the mutex (or before a worker exists). Dispose only on host
 * control after unlock, once no remaining child can mutate the ownership graph. */
int lb_engine_is_detached(const LbEngine *);
void lb_engine_release_detached(LbEngine *);
/* Publication follows complete construction. Release follows physical child
 * destruction, never logical stop. Caller obeys serialized/no-reentry contract. */
void lb_engine_space_published(LbEngine *);
void lb_engine_space_released(LbEngine *);
LbEngineLock lb_engine_lock(LbEngine *);
void lb_engine_unlock(LbEngine *,LbEngineLock);
int lb_engine_held(const LbEngine *);
#endif
