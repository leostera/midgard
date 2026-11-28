/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_WORLD_INTERNAL_H
#define LIBBEAM_CORE_WORLD_INTERNAL_H
#include "world.h"
#include "code_internal.h"
#include "executor.h"
#include "alloc_internal.h"
#include "work_budget.h"
typedef struct BeamTimer BeamTimer;
/* A world's `sched` word. At most one of QUEUED (in a worker's slot or FIFO),
 * RUNNING, TIMED (a worker's deadline heap) and VIRTUAL (the virtual FIFO); none is
 * idle. WOKEN: scheduled while running, its worker requeues it. UNLINKED: gone
 * from the Engine; a worker that still holds it frees it. */
enum {
    BEAM_SCHED_QUEUED=1, BEAM_SCHED_RUNNING=2, BEAM_SCHED_WOKEN=4,
    BEAM_SCHED_TIMED=8, BEAM_SCHED_VIRTUAL=16, BEAM_SCHED_UNLINKED=32
};
typedef enum { BEAM_WORLD_LOADING, BEAM_WORLD_RUNNING, BEAM_WORLD_STOPPING, BEAM_WORLD_RECLAIMED } BeamWorldPhase;
/* A registered name other worlds may bind to; the atom belongs to this world.
 * `registered` counts processes under that name, kept by the registry. */
typedef struct BeamWorldExport { struct BeamWorldExport *next; Eterm name; size_t registered; } BeamWorldExport;
/* A message to an exposed name, encoded by the sender and decoded by the
 * receiver. Bytes in its inbox's own scope, outside both worlds' accounting. */
typedef struct BeamInboxMessage { struct BeamInboxMessage *next; Eterm exposed; size_t size; unsigned char bytes[]; } BeamInboxMessage;
/* How other worlds reach this one. Senders on other workers hold only the
 * inbox mutex, never this world's lock. It outlives the world while bindings
 * name it, so a sender can always tell a stopped target from a live one.
 * Lock order: a world lock, then an inbox mutex, then the Engine mutex. */
typedef struct BeamWorldInbox {
    pthread_mutex_t mutex;
    BeamWorld *world; /* NULL once the world stops: nothing more is accepted */
    BeamWorldExport *exports; /* added before start, Engine-domain records */
    BeamInboxMessage *head, *tail;
    size_t bytes;
    /* Where messages live, under `mutex`: a scope of the Engine domain, so
     * sending and receiving never take the Engine mutex. */
    BeamAllocDomain messages;
    size_t references; /* the world and each binding to it; Engine mutex */
} BeamWorldInbox;
/* `local` (this world's atom) names `exposed` (target's atom) in target. */
typedef struct BeamWorldBinding {
    struct BeamWorldBinding *next;
    Eterm local,exposed;
    BeamWorldInbox *target;
} BeamWorldBinding;
/* Everything inside a world is guarded by its lock: `mutex`, or the Engine
 * mutex when the Engine is serial. A worker runs the world only while it holds
 * that lock, and host control takes it for every operation on the world. */
struct BeamWorld {
    BeamEngine *engine;
    pthread_mutex_t mutex;
    BeamAllocDomain domain;
    BeamResourceLimits limits;
    BeamCodeSpace *space;
    BeamWorld *next;
    BeamCall *calls;
    BeamWorkBudget *budgets;
    BeamTask *tasks, *cursor; /* this world's processes, run round-robin */
    BeamTimer *timers; /* owned delayed-message records, canceled before namespace teardown */
    BeamWorldInbox *inbox;
    BeamWorldBinding *bindings; /* Engine-domain control records, immutable after start */
    uint64_t virtual_monotonic_ns, virtual_epoch_ns, next_timer_sequence;
    int virtual_time, virtual_auto_advance;
    size_t references, outstanding, queued_bytes;
    BeamWorldPhase phase;
    int owner_live;
    int control_borrow; /* host control holds this world's lock */
    int host_waiting;   /* atomic: host control wants the lock; the worker yields */
    /* A host blocked in beam_call_wait/beam_reclamation_wait sleeps here, on
     * the world lock, until a call settles or the world is reclaimed. */
    pthread_cond_t settled;
    size_t host_sleepers;
    /* Where the scheduler has the world: one atomic word of BEAM_SCHED_*
     * bits (RFD0002 phase 2). `ready_next` links it in a worker's FIFO, under
     * that worker's queue lock. `home` is the worker that last ran it, where
     * host-made work for it goes. While TIMED it sits in `timed_on`'s deadline
     * heap at `timed_index` until `wake_at`, under that worker's queue lock; in
     * the virtual FIFO, under the Engine mutex. */
    int sched;
    struct BeamWorker *home, *timed_on; /* atomic */
    BeamWorld *ready_next, *virtual_next;
    uint64_t wake_at;
    size_t timed_index;
    int in_virtual; /* in the virtual FIFO, maybe stale: `sched` decides */
    int unlinked; /* the last reference is gone: removed from the Engine */
    int dead;     /* final reference dropped under the world lock; freed on leave */
};
struct BeamCall {
    BeamWorld *world;
    BeamCall *next;
    BeamTask *task;
    BeamWorkBudget *budget;
    unsigned char *bytes;
    size_t size, charge;
    BeamWorldStatus status;
    const BeamCapabilityFailure *capability_failure; /* static, survives physical reclamation */
    int owner_live, slot_held, consumed;
};
struct BeamReclamation { BeamWorld *world; int consumed; };
/* Serialized host-control variants, shared with the public operations. Require
 * the world's lock or a host freeze (beam_engine_enter); they never interpret guest code.
 * Keeping publication and cancellation in one borrow exposes the genuinely
 * queued state without adding scheduler gates or timing-dependent tests. */
BeamWorldStatus beam_world_start_locked(BeamWorld *,BeamBytesView,BeamBytesView,BeamBytesView,BeamCall **);
BeamWorldStatus beam_call_cancel_locked(BeamCall *);
BeamWorldStatus beam_world_stop_locked(BeamWorld *,BeamReclamation **);
/* These helpers run with the world lock held, including on a worker.
 * Completion is an owned runtime operation, never an arbitrary host callback. */
/* Worker-side lookup of a bound name; charges one unit per record visited. */
const BeamWorldBinding *beam_world_binding_find(const BeamWorld *,Eterm local,Uint *cost);
/* Whether the inbox's world is running with a process under `exposed`. */
int beam_world_inbox_registered(BeamWorldInbox *,Eterm exposed,Uint *cost);
/* Queues a copy of the bytes for `exposed`, then delivers at once if the
 * target is idle, or wakes it. Dropped when the target stopped or is full. */
void beam_world_inbox_post(BeamWorldInbox *,Eterm exposed,const unsigned char *,size_t);
/* Registry hook: a process registered (+1) or unregistered (-1) `name`. */
void beam_world_note_registered(BeamWorld *,Eterm name,int delta);
/* Scheduling, from host control or a worker: the world has work. */
void beam_world_schedule(BeamWorld *);
/* Worker side: decode every queued inbox message into its receiver. */
void beam_world_drain_inbox(BeamWorld *);
int beam_world_inbox_pending(BeamWorld *);
/* Engine mutex held. Unlink returns whether the caller frees the world; if a
 * worker already took it, that worker frees it. Destroy frees an unlinked world. */
int beam_world_unlink_locked(BeamWorld *);
void beam_world_destroy_locked(BeamWorld *);
/* Host control holds the world (its lock, or a freeze). */
int beam_world_host_borrowed(const BeamWorld *);
void beam_call_complete(BeamCall *,BeamProcess *,BeamTaskStatus);
void beam_call_discard_completed(BeamCall *);
void beam_world_retire_step(BeamWorld *);
BeamEngineStatus beam_task_create_call_locked(BeamEngine *,const BeamCodeEntry *,BeamBytesView,BeamCall *,BeamTask **);
typedef struct BeamMonitor BeamMonitor;
typedef struct BeamSpawnMfa BeamSpawnMfa;
typedef struct BeamLink BeamLink;
BeamProcessStatus beam_task_spawn_fun_linked_locked(BeamWorld *,BeamProcess *,Eterm,BeamLink *,Eterm *);
BeamProcessStatus beam_task_spawn_mfa_linked_locked(BeamWorld *,BeamProcess *,const BeamSpawnMfa *,BeamLink *,Eterm *);
BeamProcessStatus beam_task_spawn_mfa_linked_monitored_locked(BeamWorld *,BeamProcess *,const BeamSpawnMfa *,BeamMonitor *,BeamLink *,Eterm *);
BeamProcessStatus beam_task_spawn_mfa_monitored_locked(BeamWorld *,BeamProcess *,const BeamSpawnMfa *,BeamMonitor *,Eterm *);
BeamProcessStatus beam_task_spawn_fun_monitored_locked(BeamWorld *,BeamProcess *,Eterm,BeamMonitor *,Eterm *);
BeamProcessStatus beam_task_spawn_fun_locked(BeamWorld *,BeamProcess *,Eterm,Eterm *);
BeamProcessStatus beam_task_spawn_mfa_locked(BeamWorld *,BeamProcess *,const BeamSpawnMfa *,Eterm *);
/* Internal component seam: use a worker-produced retained closure, without
 * exposing the source process or interpreting on the host control thread. */
BeamProcessStatus beam_task_spawn_result_locked(BeamWorld *,BeamTask *,Eterm *);
void beam_task_cancel_world_children_locked(BeamWorld *);
void beam_task_cancel_family_locked(BeamWorkBudget *,BeamTaskStatus);
void beam_world_close_for_limit_locked(BeamWorld *);
void beam_task_cancel_locked(BeamTask *);
void beam_task_release_locked(BeamTask *);
#endif
