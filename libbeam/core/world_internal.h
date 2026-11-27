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
typedef struct LbTimer LbTimer;
typedef enum { LB_WORLD_LOADING, LB_WORLD_RUNNING, LB_WORLD_STOPPING, LB_WORLD_RECLAIMED } LbWorldPhase;
/* A registered name other worlds may bind to; the atom belongs to this world.
 * `registered` counts processes under that name, kept by the registry. */
typedef struct LbWorldExport { struct LbWorldExport *next; Eterm name; size_t registered; } LbWorldExport;
/* A message to an exposed name, encoded by the sender and decoded by the
 * receiver. Engine-domain bytes outside both worlds' accounting. */
typedef struct LbInboxMessage { struct LbInboxMessage *next; Eterm exposed; size_t size; unsigned char bytes[]; } LbInboxMessage;
/* How other worlds reach this one. Senders on other workers hold only the
 * inbox mutex, never this world's lock. It outlives the world while bindings
 * name it, so a sender can always tell a stopped target from a live one.
 * Lock order: a world lock, then an inbox mutex, then the Engine mutex. */
typedef struct LbWorldInbox {
    pthread_mutex_t mutex;
    LbWorld *world; /* NULL once the world stops: nothing more is accepted */
    LbWorldExport *exports; /* added before start, Engine-domain records */
    LbInboxMessage *head, *tail;
    size_t bytes;
    size_t references; /* the world and each binding to it; Engine mutex */
} LbWorldInbox;
/* `local` (this world's atom) names `exposed` (target's atom) in target. */
typedef struct LbWorldBinding {
    struct LbWorldBinding *next;
    Eterm local,exposed;
    LbWorldInbox *target;
} LbWorldBinding;
/* Everything inside a world is guarded by its lock: `mutex`, or the Engine
 * mutex when the Engine is serial. A worker runs the world only while it holds
 * that lock, and host control takes it for every operation on the world. */
struct LbWorld {
    LbEngine *engine;
    pthread_mutex_t mutex;
    LbAllocDomain domain;
    LbResourceLimits limits;
    LbCodeSpace *space;
    LbWorld *next;
    LbCall *calls;
    LbWorkBudget *budgets;
    LbTask *tasks, *cursor; /* this world's processes, run round-robin */
    LbTimer *timers; /* owned delayed-message records, canceled before namespace teardown */
    LbWorldInbox *inbox;
    LbWorldBinding *bindings; /* Engine-domain control records, immutable after start */
    uint64_t virtual_monotonic_ns, virtual_epoch_ns, next_timer_sequence;
    int virtual_time, virtual_auto_advance;
    size_t references, outstanding, queued_bytes;
    LbWorldPhase phase;
    int owner_live;
    int control_borrow; /* host control holds this world's lock */
    int host_waiting;   /* atomic: host control wants the lock; the worker yields */
    /* Scheduler state, guarded by the Engine mutex. */
    LbWorld *ready_next, *timed_next;
    int queued, in_timed, running, woken;
    int unlinked; /* the last reference is gone: removed from the Engine */
    int orphan;   /* freed by the worker that took it before it was unlinked */
    int dead;     /* final reference dropped under the world lock; freed on leave */
};
struct LbCall {
    LbWorld *world;
    LbCall *next;
    LbTask *task;
    LbWorkBudget *budget;
    unsigned char *bytes;
    size_t size, charge;
    LbWorldStatus status;
    const LbCapabilityFailure *capability_failure; /* static, survives physical reclamation */
    int owner_live, slot_held, consumed;
};
struct LbReclamation { LbWorld *world; int consumed; };
/* Serialized host-control variants, shared with the public operations. Require
 * the world's lock or a host freeze (lb_engine_enter); they never interpret guest code.
 * Keeping publication and cancellation in one borrow exposes the genuinely
 * queued state without adding scheduler gates or timing-dependent tests. */
LbWorldStatus lb_world_start_locked(LbWorld *,LbBytesView,LbBytesView,LbBytesView,LbCall **);
LbWorldStatus lb_call_cancel_locked(LbCall *);
LbWorldStatus lb_world_stop_locked(LbWorld *,LbReclamation **);
/* These helpers run with the world lock held, including on a worker.
 * Completion is an owned runtime operation, never an arbitrary host callback. */
/* Worker-side lookup of a bound name; charges one unit per record visited. */
const LbWorldBinding *lb_world_binding_find(const LbWorld *,Eterm local,Uint *cost);
/* Whether the inbox's world is running with a process under `exposed`. */
int lb_world_inbox_registered(LbWorldInbox *,Eterm exposed,Uint *cost);
/* Queues a copy of the bytes for `exposed`, then delivers at once if the
 * target is idle, or wakes it. Dropped when the target stopped or is full. */
void lb_world_inbox_post(LbWorldInbox *,Eterm exposed,const unsigned char *,size_t);
/* Registry hook: a process registered (+1) or unregistered (-1) `name`. */
void lb_world_note_registered(LbWorld *,Eterm name,int delta);
/* Scheduling, from host control or a worker: the world has work. */
void lb_world_schedule(LbWorld *);
/* Worker side: decode every queued inbox message into its receiver. */
void lb_world_drain_inbox(LbWorld *);
int lb_world_inbox_pending(LbWorld *);
/* Engine mutex held. Unlink returns whether the caller frees the world; if a
 * worker already took it, that worker frees it. Destroy frees an unlinked world. */
int lb_world_unlink_locked(LbWorld *);
void lb_world_destroy_locked(LbWorld *);
/* Host control holds the world (its lock, or a freeze). */
int lb_world_host_borrowed(const LbWorld *);
void lb_call_complete(LbCall *,LbProcess *,LbTaskStatus);
void lb_call_discard_completed(LbCall *);
void lb_world_retire_step(LbWorld *);
LbEngineStatus lb_task_create_call_locked(LbEngine *,const LbCodeEntry *,LbBytesView,LbCall *,LbTask **);
typedef struct LbMonitor LbMonitor;
typedef struct LbSpawnMfa LbSpawnMfa;
typedef struct LbLink LbLink;
LbProcessStatus lb_task_spawn_fun_linked_locked(LbWorld *,LbProcess *,Eterm,LbLink *,Eterm *);
LbProcessStatus lb_task_spawn_mfa_linked_locked(LbWorld *,LbProcess *,const LbSpawnMfa *,LbLink *,Eterm *);
LbProcessStatus lb_task_spawn_mfa_linked_monitored_locked(LbWorld *,LbProcess *,const LbSpawnMfa *,LbMonitor *,LbLink *,Eterm *);
LbProcessStatus lb_task_spawn_mfa_monitored_locked(LbWorld *,LbProcess *,const LbSpawnMfa *,LbMonitor *,Eterm *);
LbProcessStatus lb_task_spawn_fun_monitored_locked(LbWorld *,LbProcess *,Eterm,LbMonitor *,Eterm *);
LbProcessStatus lb_task_spawn_fun_locked(LbWorld *,LbProcess *,Eterm,Eterm *);
LbProcessStatus lb_task_spawn_mfa_locked(LbWorld *,LbProcess *,const LbSpawnMfa *,Eterm *);
/* Internal component seam: use a worker-produced retained closure, without
 * exposing the source process or interpreting on the host control thread. */
LbProcessStatus lb_task_spawn_result_locked(LbWorld *,LbTask *,Eterm *);
void lb_task_cancel_world_children_locked(LbWorld *);
void lb_task_cancel_family_locked(LbWorkBudget *,LbTaskStatus);
void lb_world_close_for_limit_locked(LbWorld *);
void lb_task_cancel_locked(LbTask *);
void lb_task_release_locked(LbTask *);
#endif
