/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_ENGINE_H
#define LIBBEAM_CORE_ENGINE_H
#include "alloc.h"
#include "resource_policy.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct BeamEngine BeamEngine;
typedef enum {
    BEAM_ENGINE_OK, BEAM_ENGINE_INVALID, BEAM_ENGINE_NO_MEMORY,
    BEAM_ENGINE_BUSY, BEAM_ENGINE_CLOSED
} BeamEngineStatus;

/* Serialized C ownership root for the actual execution catalog and allocation
 * substrate. Creates no world, worker, OTP service or process-wide claim.
 * Allocator callbacks/context outlive all retained children and this handle.
 * Internal allocator hooks run on workers and must not reenter the Engine/domain. Public C++ uses the default allocator. */
BeamEngineStatus beam_engine_create_with_limits(const BeamSystemAllocator *,const BeamResourceLimits *,BeamEngine **);
BeamEngineStatus beam_engine_create(const BeamSystemAllocator *,BeamEngine **);
/* worker_threads 0 selects one worker per online CPU with the default
 * allocator, and one worker with a custom allocator. With more than one
 * worker, Isolates run in parallel and a custom allocator is called from
 * several threads at once, so it must be thread-safe. One worker runs one
 * thing at a time, as earlier versions did. */
/* settled, when set, is called with settled_context after one or more calls
 * settle or an Isolate's reclamation completes on a worker. It runs on that
 * worker, outside every libbeam lock. Calls may be coalesced or spurious, and
 * none is lost: the host polls what it waits on after each one. What settles
 * inside host control (a cancel that finishes a call, a stop that reclaims at
 * once) isn't announced; the host polls after it. The callback must not call
 * libbeam or block, only wake the host. It and its context stay valid until
 * shutdown succeeds (RFD0004). */
typedef struct {
    unsigned worker_threads;
    void (*settled)(void *context);
    void *settled_context;
} BeamEngineOptions;
BeamEngineStatus beam_engine_create_with_options(const BeamSystemAllocator *,const BeamResourceLimits *,
                                             const BeamEngineOptions *,BeamEngine **);
/* Busy refusal is nonmutating. Success releases execution resources; a finite
 * closed control handle remains until release. Any lazily admitted executor
 * worker is stopped and joined before its synchronization storage is destroyed. */
BeamEngineStatus beam_engine_shutdown(BeamEngine *);
int beam_engine_is_open(const BeamEngine *);
/* Nanoseconds until the earliest timer an Isolate waits on: 0 once one is due,
 * UINT64_MAX while none waits. A host that runs the Engine itself
 * (BEAM_HOST_DRIVEN) lets that much time pass, then waits on its call again. */
uint64_t beam_engine_next_timer_ns(BeamEngine *);
/* Whether this build runs the Engine on the host's thread (BEAM_HOST_DRIVEN):
 * a wait that ends early then means nothing runs until a timer is due. */
int beam_engine_host_driven(void);
/* Consume the single host-owner reference. Existing children keep the substrate
 * alive; the last physical child release finishes cleanup if the host dropped it.
 * No owner resurrection, forced child free, retained singleton or host exit. */
void beam_engine_release(BeamEngine *);
#ifdef __cplusplus
}
#endif
#endif
