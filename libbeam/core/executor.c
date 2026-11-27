/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Joinable Engine workers driving the existing generated BEAM interpreter.
 * Each world runs on one worker at a time, under its lock; different worlds
 * run in parallel. See docs/rfds/RFD0001-multithreaded-engine.md.
 * No independent VM, tenant TLS, ambient native callbacks or process startup.
 */
#define _POSIX_C_SOURCE 200809L
#include "executor.h"
#include "receive.h"
#include "timer.h"
#include <time.h>
#include <errno.h>
#include "code_internal.h"
#include "binary.h"
#include "world_internal.h"
#include "process_internal.h"
#include "work_budget_internal.h"
#include <sched.h>
#if defined(__APPLE__)
/* Darwin's monotonic relative wait, hidden by _POSIX_C_SOURCE. */
int pthread_cond_timedwait_relative_np(pthread_cond_t *,pthread_mutex_t *,const struct timespec *);
#endif

struct BeamTask {
    BeamEngine *engine;
    BeamAllocDomain *domain;
    BeamTask *next;
    BeamProcess *process;
    BeamCall *completion;
    BeamWorld *world; /* borrowed until that world's serialized stop drains children */
    int background;
    BeamTaskStatus status;
};
static void checked(int status) { if(status) abort(); } /* ownership invariant */
uint64_t beam_monotonic_ns(void)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now) || now.tv_sec<0) return UINT64_MAX;
    return (uint64_t)now.tv_sec*UINT64_C(1000000000)+(uint64_t)now.tv_nsec;
}
uint64_t beam_deadline_after(uint64_t timeout_ns)
{
    uint64_t now=beam_monotonic_ns();
    if(timeout_ns==UINT64_MAX || now==UINT64_MAX || timeout_ns>UINT64_MAX-now) return UINT64_MAX;
    return now+timeout_ns;
}
int beam_cond_init_monotonic(pthread_cond_t *cond)
{
#if defined(__APPLE__)
    return pthread_cond_init(cond,NULL); /* waits use the relative, monotonic form */
#else
    pthread_condattr_t attr;
    if(pthread_condattr_init(&attr)) return -1;
    int status=pthread_condattr_setclock(&attr,CLOCK_MONOTONIC);
    if(!status) status=pthread_cond_init(cond,&attr);
    pthread_condattr_destroy(&attr); return status;
#endif
}
int beam_cond_wait_until(pthread_cond_t *cond,pthread_mutex_t *mutex,uint64_t deadline_ns)
{
    if(deadline_ns==UINT64_MAX) { checked(pthread_cond_wait(cond,mutex)); return 0; }
    uint64_t now=beam_monotonic_ns();
    if(now==UINT64_MAX || now>=deadline_ns) return ETIMEDOUT;
#if defined(__APPLE__)
    uint64_t wait=deadline_ns-now;
    struct timespec relative={(time_t)(wait/UINT64_C(1000000000)),(long)(wait%UINT64_C(1000000000))};
    int status=pthread_cond_timedwait_relative_np(cond,mutex,&relative);
#else
    struct timespec until={(time_t)(deadline_ns/UINT64_C(1000000000)),(long)(deadline_ns%UINT64_C(1000000000))};
    int status=pthread_cond_timedwait(cond,mutex,&until);
#endif
    if(status==ETIMEDOUT) return ETIMEDOUT;
    checked(status); return 0;
}
/* The Engine whose mutex this thread holds, so short critical sections nest
 * inside a host freeze, a serial world lock or a raw task without deadlock. */
static _Thread_local BeamEngine *held_engine;
BeamEngineLock beam_engine_lock(BeamEngine *engine)
{
    BeamEngineLock lock={held_engine,0};
    if(held_engine!=engine) {
        checked(pthread_mutex_lock(&engine->mutex)); held_engine=engine; lock.locked=1;
    }
    return lock;
}
void beam_engine_unlock(BeamEngine *engine,BeamEngineLock lock)
{
    if(!lock.locked) return;
    held_engine=lock.previous; checked(pthread_mutex_unlock(&engine->mutex));
}
int beam_engine_held(const BeamEngine *engine) { return held_engine==engine; }
/* A host freeze: every world is at rest and none starts, so raw component
 * code and tests may inspect or mutate any state, as with the old single mutex. */
void beam_engine_enter(BeamEngine *engine)
{
    BeamEngineLock lock=beam_engine_lock(engine);
    assert(lock.locked && !engine->control_borrow);
    ++engine->freezes;
    while(engine->running) checked(pthread_cond_wait(&engine->quiet,&engine->mutex));
    engine->control_borrow=1; engine->freeze=lock;
}
void beam_engine_leave(BeamEngine *engine)
{
    int detached;
    assert(engine->control_borrow); engine->control_borrow=0;
    --engine->freezes;
    if(engine->worker_started) checked(pthread_cond_broadcast(&engine->wake));
    detached=beam_engine_is_detached(engine);
    beam_engine_unlock(engine,engine->freeze);
    if(detached) beam_engine_release_detached(engine);
}
BeamEngineStatus beam_executor_init(BeamEngine *engine,unsigned worker_threads)
{
    void *memory;
    if(!worker_threads || beam_alloc_domain_allocate(engine->domain,worker_threads*sizeof(pthread_t),&memory)!=BEAM_ALLOC_OK)
        return BEAM_ENGINE_NO_MEMORY;
    if(pthread_mutex_init(&engine->mutex,NULL)) { beam_release(engine->domain,memory); return BEAM_ENGINE_NO_MEMORY; }
    if(pthread_cond_init(&engine->wake,NULL)) {
        checked(pthread_mutex_destroy(&engine->mutex)); beam_release(engine->domain,memory); return BEAM_ENGINE_NO_MEMORY;
    }
    if(pthread_cond_init(&engine->quiet,NULL)) {
        checked(pthread_cond_destroy(&engine->wake)); checked(pthread_mutex_destroy(&engine->mutex));
        beam_release(engine->domain,memory); return BEAM_ENGINE_NO_MEMORY;
    }
    engine->workers=memory; engine->worker_count=worker_threads; engine->serial=worker_threads==1;
    engine->sync_ready=1; return BEAM_ENGINE_OK;
}
void beam_executor_shutdown(BeamEngine *engine)
{
    if(!engine->sync_ready) return;
    assert(!engine->tasks && !engine->worlds);
    checked(pthread_mutex_lock(&engine->mutex));
    engine->worker_stop=1;
    checked(pthread_cond_broadcast(&engine->wake));
    checked(pthread_mutex_unlock(&engine->mutex));
    for(unsigned i=0;i<engine->workers_started;++i) checked(pthread_join(engine->workers[i],NULL));
    checked(pthread_cond_destroy(&engine->quiet));
    checked(pthread_cond_destroy(&engine->wake));
    checked(pthread_mutex_destroy(&engine->mutex));
    beam_release(engine->domain,engine->workers); engine->workers=NULL;
    engine->workers_started=0; engine->worker_started=0; engine->sync_ready=0;
}
static BeamTask *runnable(BeamTask *tasks,BeamTask *cursor)
{
    BeamTask *first=cursor?cursor:tasks,*task=first;
    if(!first) return NULL;
    do {
        if(task->status==BEAM_TASK_PENDING) {
            BeamProcessStatus status=beam_receive_timer_poll(task->process);
            if(status!=BEAM_PROCESS_READY) { task->process->status=status; task->process->waiting=0; }
            if(!task->process->waiting) return task;
        }
        task=task->next?task->next:tasks;
    } while(task!=first);
    return NULL;
}
static int sleeps_until_deadline(const BeamTask *tasks)
{
    for(const BeamTask *task=tasks;task;task=task->next)
        if(task->status==BEAM_TASK_PENDING && task->process->waiting && (task->process->flags&F_INSLPQUEUE)) return 1;
    return 0;
}
/* An auto-advance Isolate moves only to its own earliest pending deadline, and
 * only when nothing else in the Engine could run first: no other world is
 * ready or running. So time moves exactly as it did on one shared worker. */
static int advance_idle_virtual_world(BeamWorld *world)
{
    if(!world->virtual_time || !world->virtual_auto_advance || world->phase!=BEAM_WORLD_RUNNING) return 0;
    uint64_t next=0;
    int found=beam_timer_world_next_deadline(world,&next);
    for(BeamTask *task=world->tasks;task;task=task->next) {
        BeamProcess *process=task->process;
        if(task->status==BEAM_TASK_PENDING && process && process->waiting &&
           (process->flags&F_INSLPQUEUE) && (!found || process->receive_deadline<next)) {
            next=process->receive_deadline; found=1;
        }
    }
    if(!found || next<=world->virtual_monotonic_ns) return 0;
    BeamEngine *engine=world->engine;
    BeamEngineLock lock=beam_engine_lock(engine);
    int alone=!engine->ready && engine->running==1;
    beam_engine_unlock(engine,lock);
    if(!alone) return 0;
    world->virtual_monotonic_ns=next;
    return 1;
}
typedef enum { NO_FAILURE, MEMORY_FAILURE, WORK_FAILURE, ALLOCATION_FAILURE } TaskFailure;
static TaskFailure finish_task(BeamTask *task,BeamTaskStatus status)
{
    BeamCall *call=task->completion;
    TaskFailure limited=status==BEAM_TASK_MEMORY_LIMIT?MEMORY_FAILURE:
        status==BEAM_TASK_WORK_LIMIT?WORK_FAILURE:status==BEAM_TASK_NO_MEMORY?ALLOCATION_FAILURE:NO_FAILURE;
    if(status!=BEAM_TASK_CANCELLED && status!=BEAM_TASK_MEMORY_LIMIT &&
       status!=BEAM_TASK_WORK_LIMIT && status!=BEAM_TASK_CAPABILITY_DENIED) {
        beam_link_exit(task->process,1);
        beam_monitor_exit(task->process,1);
        if(beam_alloc_domain_failure(task->domain)==BEAM_ALLOC_LIMIT) { status=BEAM_TASK_MEMORY_LIMIT; limited=MEMORY_FAILURE; }
        if(beam_alloc_domain_failure(task->domain)==BEAM_ALLOC_WORK_LIMIT) { status=BEAM_TASK_WORK_LIMIT; limited=WORK_FAILURE; }
        if(beam_alloc_domain_failure(task->domain)==BEAM_ALLOC_NO_MEMORY) { status=BEAM_TASK_NO_MEMORY; limited=ALLOCATION_FAILURE; }
    }
    if(status==BEAM_TASK_WORK_LIMIT && call && task->domain->failed_work && call->budget!=task->domain->failed_work)
        status=BEAM_TASK_CANCELLED;
    /* A denial belongs to its causal owner, not an unrelated root whose
     * execution happened to borrow that owner's work. */
    if(status==BEAM_TASK_CAPABILITY_DENIED && call && !call->budget->capability_failure)
        status=BEAM_TASK_CANCELLED;
    task->status=status;
    if(call) {
        beam_call_complete(call,task->process,status);
        if(call->status==BEAM_WORLD_MEMORY_LIMIT) { task->status=BEAM_TASK_MEMORY_LIMIT; limited=MEMORY_FAILURE; }
        if(call->status==BEAM_WORLD_WORK_LIMIT) { task->status=BEAM_TASK_WORK_LIMIT; limited=WORK_FAILURE; }
        if(call->status==BEAM_WORLD_NO_MEMORY) { task->status=BEAM_TASK_NO_MEMORY; limited=ALLOCATION_FAILURE; }
        // A foreign causal owner can turn this root's completion into CANCELLED,
        // but its original failure must still trigger family/world containment.
        if(beam_alloc_domain_failure(task->domain)==BEAM_ALLOC_LIMIT) limited=MEMORY_FAILURE;
        if(beam_alloc_domain_failure(task->domain)==BEAM_ALLOC_WORK_LIMIT) limited=WORK_FAILURE;
        if(beam_alloc_domain_failure(task->domain)==BEAM_ALLOC_NO_MEMORY) limited=ALLOCATION_FAILURE;
        beam_work_domain_borrow(task->domain,NULL);
        beam_process_destroy(task->process); task->process=NULL;
        if(!call->owner_live) {
            beam_task_release_locked(task); call->task=NULL; beam_call_discard_completed(call);
        }
    } else if(task->background) {
        beam_work_domain_borrow(task->domain,NULL);
        beam_task_release_locked(task);
    } else if(status==BEAM_TASK_CANCELLED) {
        beam_work_domain_borrow(task->domain,NULL);
        beam_process_destroy(task->process); task->process=NULL;
    }
    return limited;
}
void beam_task_cancel_family_locked(BeamWorkBudget *budget,BeamTaskStatus originating_status)
{
    assert(budget && !budget->domain->work);
    if(beam_work_budget_retain(budget)!=BEAM_ALLOC_OK) abort(); // Physical lease count cannot approach SIZE_MAX.
    BeamWorld *world=budget->world;
    if(budget->call && budget->call->status==BEAM_WORLD_PENDING)
        finish_task(budget->call->task,originating_status);
    /* A transient host allocation failure aborts its family, including an
     * unmonitored child, while preserving the existing namespace retry policy.
     * Configured limits, denial and explicit cancellation still close escaped
     * namespaces. Monitored dependants receive infrastructure failure, not DOWN. */
    if(budget->escaped && originating_status!=BEAM_TASK_NO_MEMORY) beam_world_close_for_limit_locked(world);
    else {
        BeamTask *task=world->tasks,*next;
        while(task) {
            next=task->next;
            if(task->status==BEAM_TASK_PENDING && task->process->work_birth==budget)
                finish_task(task,BEAM_TASK_CANCELLED);
            task=next;
        }
    }
    beam_work_budget_release(budget);
}
static void step(BeamTask *task)
{
    /* Scheduling bounds are separate from stable causal invocation credit. */
    BeamWorld *world=task->world; BeamAllocDomain *domain=task->domain;
    TaskFailure limited=NO_FAILURE; int denied=0;
    beam_alloc_domain_begin_operation(domain);
    beam_work_domain_borrow(domain,task->process->work_active);
    BeamProcessStatus result=beam_process_run(task->process,1024,128);
    if(beam_alloc_domain_failure(domain)==BEAM_ALLOC_LIMIT || beam_alloc_domain_failure(domain)==BEAM_ALLOC_NO_MEMORY) {
        task->process->status=BEAM_PROCESS_NO_MEMORY; result=BEAM_PROCESS_NO_MEMORY;
    }
    if(beam_alloc_domain_failure(domain)==BEAM_ALLOC_WORK_LIMIT) {
        task->process->status=BEAM_PROCESS_WORK_LIMIT; result=BEAM_PROCESS_WORK_LIMIT;
    }
    BeamWorkBudget *owner=domain->failed_work?domain->failed_work:task->process->work_active;
    if(beam_work_budget_retain(owner)!=BEAM_ALLOC_OK) abort();
    switch(result) {
    case BEAM_PROCESS_YIELDED: break;
    case BEAM_PROCESS_DONE: limited=finish_task(task,BEAM_TASK_DONE); break;
    case BEAM_PROCESS_EXCEPTION: limited=finish_task(task,BEAM_TASK_EXCEPTION); break;
    case BEAM_PROCESS_NO_MEMORY:
        limited=finish_task(task,beam_alloc_domain_failure(domain)==BEAM_ALLOC_LIMIT?BEAM_TASK_MEMORY_LIMIT:BEAM_TASK_NO_MEMORY); break;
    case BEAM_PROCESS_LIMIT: limited=finish_task(task,BEAM_TASK_LIMIT); break;
    case BEAM_PROCESS_WORK_LIMIT: limited=finish_task(task,BEAM_TASK_WORK_LIMIT); break;
    case BEAM_PROCESS_CAPABILITY_DENIED:
        assert(task->process->capability_failure);
        if(owner && !owner->capability_failure) owner->capability_failure=task->process->capability_failure;
        denied=1;
        limited=finish_task(task,BEAM_TASK_CAPABILITY_DENIED); break;
    /* Invalid runtime state is a task refusal, never a reason to abort the
     * shared Engine worker and every other isolate using it. */
    case BEAM_PROCESS_INVALID: case BEAM_PROCESS_REFUSED:
        limited=finish_task(task,BEAM_TASK_REFUSED); break;
    case BEAM_PROCESS_ENVIRONMENT: limited=finish_task(task,BEAM_TASK_ENVIRONMENT); break;
    default: abort();
    }
    if(domain->failed_work && owner!=domain->failed_work) {
        BeamWorkBudget *causal=domain->failed_work;
        if(beam_work_budget_retain(causal)!=BEAM_ALLOC_OK) abort();
        beam_work_budget_release(owner); owner=causal;
    }
    beam_work_domain_borrow(domain,NULL);
    beam_work_domain_clear_failure(domain);
    if(limited) {
        BeamTaskStatus cause=limited==WORK_FAILURE?BEAM_TASK_WORK_LIMIT:
            limited==ALLOCATION_FAILURE?BEAM_TASK_NO_MEMORY:BEAM_TASK_MEMORY_LIMIT;
        if(owner) beam_task_cancel_family_locked(owner,cause);
        else if(world) beam_world_close_for_limit_locked(world);
    } else if(denied) {
        if(owner) beam_task_cancel_family_locked(owner,BEAM_TASK_CAPABILITY_DENIED);
        else if(world) beam_world_close_for_limit_locked(world);
    }
    beam_work_budget_release(owner);
}
/* --- Scheduling. The ready, timed and world lists are under the Engine mutex. */
typedef enum { WORLD_IDLE, WORLD_TIMED, WORLD_READY } WorldState;
enum { SERIAL_QUANTUM=1, PARALLEL_QUANTUM=16 }; /* slices of up to 1024 reductions */
static void enqueue_locked(BeamEngine *engine,BeamWorld *world)
{
    if(world->unlinked || world->queued) return;
    if(world->running) { world->woken=1; return; } /* its worker requeues it */
    world->queued=1; world->ready_next=NULL;
    if(engine->ready_tail) engine->ready_tail->ready_next=world; else engine->ready=world;
    engine->ready_tail=world;
    checked(pthread_cond_signal(&engine->wake));
}
void beam_world_schedule(BeamWorld *world)
{
    BeamEngine *engine=world->engine;
    BeamEngineLock lock=beam_engine_lock(engine);
    enqueue_locked(engine,world);
    beam_engine_unlock(engine,lock);
}
static BeamWorld *pop_ready(BeamEngine *engine)
{
    BeamWorld *world=engine->ready;
    if(!world) return NULL;
    engine->ready=world->ready_next; if(!engine->ready) engine->ready_tail=NULL;
    world->ready_next=NULL; world->queued=0; return world;
}
static void add_timed(BeamEngine *engine,BeamWorld *world)
{
    if(world->in_timed) return;
    world->in_timed=1; world->timed_next=engine->timed; engine->timed=world;
}
static void flush_timed(BeamEngine *engine)
{
    BeamWorld *world=engine->timed; engine->timed=NULL;
    while(world) {
        BeamWorld *next=world->timed_next;
        world->timed_next=NULL; world->in_timed=0; enqueue_locked(engine,world);
        world=next;
    }
}
/* Engine mutex held: no worker can take the world after this. Returns whether
 * the caller frees it; a worker that already took it frees it instead. */
int beam_world_unlink_locked(BeamWorld *world)
{
    BeamEngine *engine=world->engine; BeamWorld **link;
    for(link=&engine->worlds;*link && *link!=world;link=&(*link)->next) {}
    if(!*link) abort();
    *link=world->next;
    if(world->queued) {
        BeamWorld *previous=NULL;
        for(link=&engine->ready;*link!=world;link=&(*link)->ready_next) previous=*link;
        *link=world->ready_next; if(engine->ready_tail==world) engine->ready_tail=previous;
        world->queued=0;
    }
    if(world->in_timed) {
        for(link=&engine->timed;*link!=world;link=&(*link)->timed_next) {}
        *link=world->timed_next; world->in_timed=0;
    }
    world->unlinked=1;
    if(world->running) { world->orphan=1; return 0; }
    return 1;
}
static WorldState world_state(BeamWorld *world)
{
    if(world->phase==BEAM_WORLD_STOPPING || beam_world_inbox_pending(world)) return WORLD_READY;
    if(runnable(world->tasks,world->cursor)) return WORLD_READY;
    if(world->timers || sleeps_until_deadline(world->tasks)) return WORLD_TIMED;
    return WORLD_IDLE;
}
/* World lock held. Runs up to a quantum of slices, round-robin over its tasks,
 * and yields early when host control is waiting for the lock. */
static WorldState run_world(BeamEngine *engine,BeamWorld *world)
{
    unsigned quantum=engine->serial?SERIAL_QUANTUM:PARALLEL_QUANTUM;
    beam_world_drain_inbox(world);
    for(unsigned slice=0;slice<quantum;) {
        beam_timer_poll_world(world);
        if(world->phase==BEAM_WORLD_STOPPING) { beam_world_retire_step(world); ++slice; continue; }
        BeamTask *task=runnable(world->tasks,world->cursor);
        if(!task) {
            if(advance_idle_virtual_world(world)) continue;
            break;
        }
        world->cursor=task->next?task->next:world->tasks;
        step(task); ++slice;
        if(__atomic_load_n(&world->host_waiting,__ATOMIC_ACQUIRE)) break;
    }
    return world_state(world);
}
/* Engine mutex held on entry and exit. In a serial Engine the world lock is
 * that mutex, so the world runs without letting go of it. */
static void run(BeamEngine *engine,BeamWorld *world)
{
    world->running=1; ++engine->running;
    BeamEngineLock held={NULL,1};
    if(!engine->serial) {
        beam_engine_unlock(engine,held);
        checked(pthread_mutex_lock(&world->mutex));
    }
    WorldState state=world->orphan?WORLD_IDLE:run_world(engine,world);
    if(!engine->serial) {
        checked(pthread_mutex_unlock(&world->mutex));
        held=beam_engine_lock(engine);
    }
    world->running=0; --engine->running;
    if(engine->freezes && !engine->running) checked(pthread_cond_broadcast(&engine->quiet));
    if(world->orphan) { beam_world_destroy_locked(world); return; }
    int woken=world->woken; world->woken=0;
    if(state==WORLD_READY || woken) enqueue_locked(engine,world);
    else if(state==WORLD_TIMED) add_timed(engine,world);
}
/* Raw component tasks belong to no world; they run under the Engine mutex. */
static int step_raw(BeamEngine *engine)
{
    BeamTask *task=runnable(engine->tasks,engine->cursor);
    if(!task) return 0;
    engine->cursor=task->next?task->next:engine->tasks;
    step(task); return 1;
}
static int poll_due(uint64_t *next_poll)
{
    struct timespec now;
    if(clock_gettime(CLOCK_MONOTONIC,&now)) return 1;
    uint64_t ms=(uint64_t)now.tv_sec*1000u+(uint64_t)now.tv_nsec/1000000u;
    if(ms<*next_poll) return 0;
    *next_poll=ms+1; return 1;
}
/* Nothing is ready. One worker sleeps a millisecond for the timed worlds and
 * raw tasks, as the single worker always did; the rest wait for work. */
static void idle(BeamEngine *engine,uint64_t *next_poll)
{
    int raw_timed=sleeps_until_deadline(engine->tasks);
    if((!engine->timed && !raw_timed) || engine->timekeeper) {
        checked(pthread_cond_wait(&engine->wake,&engine->mutex)); return;
    }
    struct timespec until;
    if(clock_gettime(CLOCK_REALTIME,&until)) {
        for(BeamTask *pending=engine->tasks;pending;pending=pending->next)
            if(pending->status==BEAM_TASK_PENDING && (pending->process->flags&F_INSLPQUEUE)) {
                pending->process->status=BEAM_PROCESS_ENVIRONMENT; pending->process->waiting=0;
            }
        *next_poll=0; return;
    }
    until.tv_nsec+=1000000;
    if(until.tv_nsec>=1000000000) { ++until.tv_sec; until.tv_nsec-=1000000000; }
    engine->timekeeper=1;
    int result=pthread_cond_timedwait(&engine->wake,&engine->mutex,&until);
    if(result!=ETIMEDOUT) checked(result);
    engine->timekeeper=0; *next_poll=0;
}
static void *worker_main(void *context)
{
    BeamEngine *engine=context; uint64_t next_poll=0;
    BeamEngineLock lock=beam_engine_lock(engine);
    while(!engine->worker_stop) {
        if(engine->freezes) { checked(pthread_cond_wait(&engine->wake,&engine->mutex)); continue; }
        if(engine->timed && poll_due(&next_poll)) flush_timed(engine);
        BeamWorld *world=NULL;
        if(!step_raw(engine) && !(world=pop_ready(engine))) { idle(engine,&next_poll); continue; }
        if(world) run(engine,world);
        if(engine->serial || !world) {
            /* No task/process pointer is used across this unlocked dispatch boundary.
             * Host cancellation/removal can now retire it physically. */
            beam_engine_unlock(engine,lock);
            sched_yield(); /* host control gets an opportunity between bounded chunks */
            lock=beam_engine_lock(engine);
        }
    }
    beam_engine_unlock(engine,lock); return NULL;
}
/* Engine mutex held. Workers start with the first task, as the single lazy
 * worker did; a partial start still runs, on fewer threads. */
static int start_workers(BeamEngine *engine)
{
    if(engine->worker_started) return 1;
    while(engine->workers_started<engine->worker_count &&
          !pthread_create(&engine->workers[engine->workers_started],NULL,worker_main,engine))
        ++engine->workers_started;
    if(!engine->workers_started) return 0;
    engine->worker_started=1; return 1;
}
static BeamEngineStatus create_locked(BeamEngine *engine,const BeamCodeEntry *entry,
                                    const void *bytes,size_t size,BeamCall *completion,BeamTask **out)
{
    BeamTask *task;
    void *memory;
    BeamProcessStatus process_status;
    BeamEngineStatus status=BEAM_ENGINE_NO_MEMORY;
    if(!out) return BEAM_ENGINE_INVALID;
    *out=NULL;
    if(!engine || !entry || entry->module->space->engine!=engine ||
       entry->entry->info.mfa.arity!=1 || size>BEAM_MAX_BINARY_BYTES || (size && !bytes)) return BEAM_ENGINE_INVALID;
    BeamAllocDomain *domain=entry->module->space->domain;
    if(beam_alloc_domain_allocate(domain,sizeof(*task),&memory)!=BEAM_ALLOC_OK) return BEAM_ENGINE_NO_MEMORY;
    task=memory; memset(task,0,sizeof(*task)); task->engine=engine; task->domain=domain; task->status=BEAM_TASK_PENDING;
    task->completion=completion; task->world=completion?completion->world:NULL;
    BeamWorkProcessLease lease;
    if(beam_work_process_prepare(completion?completion->budget:NULL,&lease)!=BEAM_ALLOC_OK) {
        beam_release(domain,task); return BEAM_ENGINE_NO_MEMORY;
    }
    process_status=beam_process_create_binary(entry,bytes,size,64,&task->process);
    if(process_status!=BEAM_PROCESS_READY) {
        status=process_status==BEAM_PROCESS_NO_MEMORY?BEAM_ENGINE_NO_MEMORY:BEAM_ENGINE_INVALID;
        beam_work_process_abort(&lease); beam_release(domain,task); return status;
    }
    beam_work_process_publish(task->process,&lease);
    BeamEngineLock lock=beam_engine_lock(engine);
    int started=start_workers(engine);
    beam_engine_unlock(engine,lock);
    if(!started) { beam_process_destroy(task->process); beam_release(domain,task); return BEAM_ENGINE_NO_MEMORY; }
    /* No fallible work after publication; the worker cannot see partial state. */
    task->process->world=task->world;
    if(task->world) {
        task->next=task->world->tasks; task->world->tasks=task;
        beam_world_schedule(task->world);
    } else {
        task->next=engine->tasks; engine->tasks=task;
        checked(pthread_cond_signal(&engine->wake));
    }
    *out=task; return BEAM_ENGINE_OK;
}
BeamEngineStatus beam_task_create_binary(BeamEngine *engine,const BeamCodeEntry *entry,
                                     const void *bytes,size_t size,BeamTask **out)
{
    BeamEngineStatus status;
    if(!out) return BEAM_ENGINE_INVALID;
    *out=NULL; if(!engine) return BEAM_ENGINE_INVALID;
    if(!beam_engine_is_open(engine)) return BEAM_ENGINE_CLOSED;
    beam_engine_enter(engine); status=create_locked(engine,entry,bytes,size,NULL,out);
    beam_engine_leave(engine); return status;
}
BeamEngineStatus beam_task_create_call_locked(BeamEngine *engine,const BeamCodeEntry *entry,
                                         BeamBytesView input,BeamCall *call,BeamTask **out)
{
    assert(beam_world_host_borrowed(call->world) && call->world->engine==engine);
    return create_locked(engine,entry,input.data,input.size,call,out);
}
/* Internal serialized spawn publication, not a host interpreter or a native
 * import admission. The real spawn effect must supply its parent/world and
 * prepare monitors/signals before making this runnable boundary available. */
typedef enum { SPAWN_CHILD, SPAWN_FROM_RETAINED_FUN } SpawnOrigin;
typedef enum { SPAWN_FUN_ENTRY, SPAWN_MFA_ENTRY } SpawnEntryKind;
typedef struct { SpawnEntryKind kind; union { Eterm fun; BeamSpawnMfa mfa; } value; } SpawnEntry;
static BeamProcessStatus spawn_locked(BeamWorld *world,BeamProcess *parent,const SpawnEntry *entry,BeamMonitor *monitor,BeamLink *link,SpawnOrigin origin,Eterm *out)
{
    if(!out) return BEAM_PROCESS_INVALID; *out=THE_NON_VALUE;
    if(!world || !parent || world->phase!=BEAM_WORLD_RUNNING ||
       parent->entry_module->space!=world->space || !world->engine->worker_started) return BEAM_PROCESS_REFUSED;
    Eterm leader=NIL;
    if(origin==SPAWN_CHILD) {
        BeamProcessStatus status=beam_process_group_leader(parent,&leader);
        if(status!=BEAM_PROCESS_READY) return status;
    }
    BeamEngine *engine=world->engine; void *memory;
    if(beam_alloc_domain_allocate(&world->domain,sizeof(BeamTask),&memory)!=BEAM_ALLOC_OK) return BEAM_PROCESS_NO_MEMORY;
    BeamTask *task=memory; memset(task,0,sizeof(*task));
    task->engine=engine; task->domain=&world->domain; task->world=world; task->background=1; task->status=BEAM_TASK_PENDING;
    BeamWorkProcessLease lease;
    if(beam_work_process_prepare(parent->work_active,&lease)!=BEAM_ALLOC_OK) {
        beam_release(task->domain,task); return BEAM_PROCESS_LIMIT;
    }
    BeamProcessStatus status;
    switch(entry->kind) {
    case SPAWN_FUN_ENTRY: status=beam_process_create_fun(parent,entry->value.fun,64,&task->process); break;
    case SPAWN_MFA_ENTRY: status=beam_process_create_mfa(parent,&entry->value.mfa,64,&task->process); break;
    default: abort();
    }
    if(status!=BEAM_PROCESS_READY) { beam_work_process_abort(&lease); beam_release(task->domain,task); return status; }
    beam_work_process_publish(task->process,&lease);
    *out=task->process->identity.id;
    task->process->world=world; task->process->group_leader=leader;
    if(link) beam_link_publish(link,task->process);
    if(monitor) beam_monitor_publish(monitor,task->process);
    task->next=world->tasks; world->tasks=task;
    beam_world_schedule(world); return BEAM_PROCESS_READY;
}
BeamProcessStatus beam_task_spawn_fun_monitored_locked(BeamWorld *world,BeamProcess *parent,Eterm fun,BeamMonitor *monitor,Eterm *out)
{
    SpawnEntry entry={.kind=SPAWN_FUN_ENTRY,.value.fun=fun};
    return spawn_locked(world,parent,&entry,monitor,NULL,SPAWN_CHILD,out);
}
BeamProcessStatus beam_task_spawn_mfa_monitored_locked(BeamWorld *world,BeamProcess *parent,const BeamSpawnMfa *mfa,BeamMonitor *monitor,Eterm *out)
{
    SpawnEntry entry={.kind=SPAWN_MFA_ENTRY,.value.mfa=*mfa};
    return spawn_locked(world,parent,&entry,monitor,NULL,SPAWN_CHILD,out);
}
BeamProcessStatus beam_task_spawn_fun_linked_locked(BeamWorld *world,BeamProcess *parent,Eterm fun,BeamLink *link,Eterm *out)
{
    SpawnEntry entry={.kind=SPAWN_FUN_ENTRY,.value.fun=fun};
    return spawn_locked(world,parent,&entry,NULL,link,SPAWN_CHILD,out);
}
BeamProcessStatus beam_task_spawn_mfa_linked_locked(BeamWorld *world,BeamProcess *parent,const BeamSpawnMfa *mfa,BeamLink *link,Eterm *out)
{
    SpawnEntry entry={.kind=SPAWN_MFA_ENTRY,.value.mfa=*mfa};
    return spawn_locked(world,parent,&entry,NULL,link,SPAWN_CHILD,out);
}
BeamProcessStatus beam_task_spawn_mfa_linked_monitored_locked(BeamWorld *world,BeamProcess *parent,const BeamSpawnMfa *mfa,BeamMonitor *monitor,BeamLink *link,Eterm *out)
{
    SpawnEntry entry={.kind=SPAWN_MFA_ENTRY,.value.mfa=*mfa};
    return spawn_locked(world,parent,&entry,monitor,link,SPAWN_CHILD,out);
}
BeamProcessStatus beam_task_spawn_fun_locked(BeamWorld *world,BeamProcess *parent,Eterm fun,Eterm *out)
{ return beam_task_spawn_fun_monitored_locked(world,parent,fun,NULL,out); }
BeamProcessStatus beam_task_spawn_mfa_locked(BeamWorld *world,BeamProcess *parent,const BeamSpawnMfa *mfa,Eterm *out)
{
    SpawnEntry entry={.kind=SPAWN_MFA_ENTRY,.value.mfa=*mfa};
    return spawn_locked(world,parent,&entry,NULL,NULL,SPAWN_CHILD,out);
}
BeamProcessStatus beam_task_spawn_result_locked(BeamWorld *world,BeamTask *source,Eterm *out)
{
    if(!out) return BEAM_PROCESS_INVALID; *out=THE_NON_VALUE;
    if(!source || source->status!=BEAM_TASK_DONE || !source->process ||
       !world || source->engine!=world->engine) return BEAM_PROCESS_REFUSED;
    /* This private component seam launches a fresh root from retained closure
     * storage, not an Erlang child of an already terminated process. */
    SpawnEntry entry={.kind=SPAWN_FUN_ENTRY,.value.fun=beam_process_result(source->process)};
    return spawn_locked(world,source->process,&entry,NULL,NULL,SPAWN_FROM_RETAINED_FUN,out);
}
void beam_task_cancel_world_children_locked(BeamWorld *world)
{
    BeamTask *task=world->tasks,*next;
    while(task) {
        next=task->next;
        if(task->background) beam_task_cancel_locked(task);
        task=next;
    }
}
BeamTaskStatus beam_task_status(BeamTask *task)
{
    BeamTaskStatus status;
    beam_engine_enter(task->engine); status=task->status; beam_engine_leave(task->engine); return status;
}
BeamTaskObservation beam_task_observe(BeamTask *task)
{
    beam_engine_enter(task->engine);
    BeamTaskObservation value={task->status,task->process?task->process->collections:0,
        task->process?task->process->waiting:0};
    beam_engine_leave(task->engine); return value;
}
Eterm beam_task_result(BeamTask *task)
{
    Eterm result=THE_NON_VALUE;
    beam_engine_enter(task->engine);
    if(task->status==BEAM_TASK_DONE && task->process) result=beam_process_result(task->process);
    beam_engine_leave(task->engine); return result;
}
Eterm beam_task_exception(BeamTask *task)
{
    Eterm result=THE_NON_VALUE;
    beam_engine_enter(task->engine);
    if(task->status==BEAM_TASK_EXCEPTION && task->process) result=beam_process_exception(task->process);
    beam_engine_leave(task->engine); return result;
}
void beam_task_cancel_locked(BeamTask *task)
{
    if(task->status==BEAM_TASK_PENDING) finish_task(task,BEAM_TASK_CANCELLED);
}
void beam_task_cancel(BeamTask *task)
{
    BeamEngine *engine=task->engine;
    beam_engine_enter(engine); beam_task_cancel_locked(task); beam_engine_leave(engine);
}
void beam_task_release_locked(BeamTask *task)
{
    BeamEngine *engine;
    BeamTask **link;
    if(!task) return;
    engine=task->engine;
    if(task->completion && task->status==BEAM_TASK_PENDING) abort();
    BeamTask **tasks=task->world?&task->world->tasks:&engine->tasks;
    BeamTask **cursor=task->world?&task->world->cursor:&engine->cursor;
    for(link=tasks;*link && *link!=task;link=&(*link)->next) {}
    if(!*link) abort();
    *link=task->next;
    if(*cursor==task) *cursor=task->next?task->next:*tasks;
    if(task->process) beam_process_destroy(task->process);
    beam_release(task->domain,task);
}
void beam_task_release(BeamTask *task)
{
    BeamEngine *engine;
    if(!task) return;
    engine=task->engine; beam_engine_enter(engine);
    beam_task_release_locked(task); beam_engine_leave(engine);
}
