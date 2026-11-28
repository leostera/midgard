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
#include <sys/types.h>
#include <sys/event.h>
#include <unistd.h>
enum { TIMEKEEPER_WAKE=1, TIMEKEEPER_DEADLINE=2 }; /* kqueue idents */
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
static void wake_worker(BeamEngine *,BeamWorker *);
static void kick_worker(BeamEngine *,BeamWorker *);
static void hint_work(BeamEngine *);
static int any_busy(BeamEngine *);
static void free_unrun_orphans(BeamEngine *);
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
 * code and tests may inspect or mutate any state, as with the old single mutex.
 * Workers mark themselves busy before they take a world and then check for a
 * freeze; the freeze counts itself first and then waits for every busy flag. */
void beam_engine_enter(BeamEngine *engine)
{
    BeamEngineLock lock=beam_engine_lock(engine);
    assert(lock.locked && !engine->control_borrow);
    __atomic_add_fetch(&engine->freezes,1,__ATOMIC_SEQ_CST);
    while(any_busy(engine)) checked(pthread_cond_wait(&engine->quiet,&engine->mutex));
    engine->control_borrow=1; engine->freeze=lock;
}
void beam_engine_leave(BeamEngine *engine)
{
    int detached;
    assert(engine->control_borrow); engine->control_borrow=0;
    __atomic_sub_fetch(&engine->freezes,1,__ATOMIC_SEQ_CST);
    if(engine->worker_started) {
        checked(pthread_cond_broadcast(&engine->wake));
        hint_work(engine); wake_worker(engine,NULL); /* raw component tasks may have become runnable */
    }
    detached=beam_engine_is_detached(engine);
    beam_engine_unlock(engine,engine->freeze);
    if(detached) beam_engine_release_detached(engine);
}
BeamEngineStatus beam_executor_init(BeamEngine *engine,unsigned worker_threads)
{
    void *memory;
    if(!worker_threads || beam_alloc_domain_allocate(engine->domain,worker_threads*sizeof(BeamWorker),&memory)!=BEAM_ALLOC_OK)
        return BEAM_ENGINE_NO_MEMORY;
    BeamWorker *workers=memory; memset(workers,0,worker_threads*sizeof(BeamWorker));
    /* Conditions start with each thread; run queues exist from the start, so
     * a world can be queued before the first worker does. */
    unsigned locks=0;
    for(;locks<worker_threads;++locks) {
        workers[locks].engine=engine; workers[locks].index=locks; workers[locks].next_deadline=UINT64_MAX;
        if(pthread_mutex_init(&workers[locks].lock,NULL)) break;
    }
    int idle_ready=locks==worker_threads && !pthread_mutex_init(&engine->idle_lock,NULL);
    int ready=idle_ready && !pthread_mutex_init(&engine->mutex,NULL);
    if(ready && pthread_cond_init(&engine->wake,NULL)) { checked(pthread_mutex_destroy(&engine->mutex)); ready=0; }
    if(ready && pthread_cond_init(&engine->quiet,NULL)) {
        checked(pthread_cond_destroy(&engine->wake)); checked(pthread_mutex_destroy(&engine->mutex)); ready=0;
    }
    if(!ready) {
        if(idle_ready) checked(pthread_mutex_destroy(&engine->idle_lock));
        while(locks) checked(pthread_mutex_destroy(&workers[--locks].lock));
        beam_release(engine->domain,memory); return BEAM_ENGINE_NO_MEMORY;
    }
    engine->timekeeper_until=UINT64_MAX;
    engine->workers=memory; engine->worker_count=worker_threads; engine->serial=worker_threads==1;
    engine->sync_ready=1; return BEAM_ENGINE_OK;
}
void beam_executor_shutdown(BeamEngine *engine)
{
    if(!engine->sync_ready) return;
    assert(!engine->tasks && !engine->worlds);
    checked(pthread_mutex_lock(&engine->mutex));
    __atomic_store_n(&engine->worker_stop,1,__ATOMIC_SEQ_CST); hint_work(engine);
    checked(pthread_cond_broadcast(&engine->wake));
    checked(pthread_mutex_unlock(&engine->mutex));
    unsigned started=engine->workers_started;
    for(unsigned i=0;i<started;++i) kick_worker(engine,&engine->workers[i]);
    for(unsigned i=0;i<started;++i) checked(pthread_join(engine->workers[i].thread,NULL));
    for(unsigned i=0;i<started;++i) checked(pthread_cond_destroy(&engine->workers[i].wake));
    free_unrun_orphans(engine);
    for(unsigned i=0;i<engine->worker_count;++i) checked(pthread_mutex_destroy(&engine->workers[i].lock));
    for(unsigned i=0;i<engine->worker_count;++i) {
        BeamWorker *worker=&engine->workers[i];
        if(worker->timed) { beam_release(engine->domain,worker->timed); worker->timed=NULL; }
        worker->timed_capacity=0;
    }
#if defined(__APPLE__)
    for(unsigned i=0;i<started;++i) if(engine->workers[i].timer_queue>=0) close(engine->workers[i].timer_queue);
#endif
    checked(pthread_cond_destroy(&engine->quiet));
    checked(pthread_cond_destroy(&engine->wake));
    checked(pthread_mutex_destroy(&engine->mutex));
    checked(pthread_mutex_destroy(&engine->idle_lock));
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
    /* Alone: this world is the only one queued or running. */
    if(__atomic_load_n(&world->engine->active,__ATOMIC_SEQ_CST)!=1) return 0;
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
/* --- Scheduling (RFD0002). Each worker owns a run queue: a FIFO of ready
 * worlds and a handoff slot, under its own lock. A world's `sched` word says
 * where it is, so making a world ready is one compare-and-swap and a push onto
 * one queue. The deadline heap, the virtual FIFO and raw tasks stay under the
 * Engine mutex, parked workers under the idle mutex. Lock order: a world, an
 * inbox, the Engine, a worker's queue, idle; no queue lock is held while
 * taking another. Nothing polls: a worker sleeps until someone gives it work,
 * or, as the timekeeper, until the earliest deadline. */
typedef enum { WORLD_IDLE, WORLD_TIMED, WORLD_VIRTUAL, WORLD_READY } WorldState;
enum { SERIAL_QUANTUM=1, PARALLEL_QUANTUM=16 }; /* slices of up to 1024 reductions */
enum { HANDOFF_STREAK=8 }; /* handoffs in a row while the worker's FIFO waits */
/* The timekeeper wakes this long after the earliest deadline and releases
 * every world due by then: one wakeup for a burst of deadlines, as Linux's
 * default timer slack does for any sleep. */
enum { TIMER_SLACK_NS=100000 };
enum { SPIN_NS=10000, MAX_SPINNERS=1 };
static _Thread_local BeamWorker *current_worker;

static int sched_load(BeamWorld *world) { return __atomic_load_n(&world->sched,__ATOMIC_ACQUIRE); }
static void sched_set(BeamWorld *world,int value) { __atomic_store_n(&world->sched,value,__ATOMIC_RELEASE); }
static int sched_swap(BeamWorld *world,int *expected,int desired)
{ return __atomic_compare_exchange_n(&world->sched,expected,desired,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE); }
/* Each side of a wakeup stores, then loads what the other side stores: a
 * pusher queues a world and then reads idle_count and spinning; a parker or a
 * spinner registers and then reads the queues. With a full fence between, at
 * least one sees the other, so no wakeup is lost. */
static void full_fence(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static unsigned started_workers(BeamEngine *engine)
{ return __atomic_load_n(&engine->workers_started,__ATOMIC_ACQUIRE); }
static int stopping(BeamEngine *engine) { return __atomic_load_n(&engine->worker_stop,__ATOMIC_ACQUIRE); }
static int frozen(BeamEngine *engine) { return __atomic_load_n(&engine->freezes,__ATOMIC_SEQ_CST)!=0; }
static void hint_work(BeamEngine *engine) { __atomic_add_fetch(&engine->work_hint,1,__ATOMIC_SEQ_CST); }
static unsigned work_hint(BeamEngine *engine) { return __atomic_load_n(&engine->work_hint,__ATOMIC_SEQ_CST); }

/* --- Run queues. */
static void queue_lock(BeamWorker *worker) { checked(pthread_mutex_lock(&worker->lock)); }
static void queue_unlock(BeamWorker *worker) { checked(pthread_mutex_unlock(&worker->lock)); }
static size_t queue_length(BeamWorker *worker) { return __atomic_load_n(&worker->ready_len,__ATOMIC_SEQ_CST); }
static void set_length(BeamWorker *worker,size_t length) { __atomic_store_n(&worker->ready_len,length,__ATOMIC_SEQ_CST); }
/* Queue lock held. Appends a chain of `count` worlds, `first` to `last`. */
static void fifo_append_locked(BeamWorker *worker,BeamWorld *first,BeamWorld *last,size_t count)
{
    last->ready_next=NULL;
    if(worker->ready_tail) worker->ready_tail->ready_next=first; else worker->ready=first;
    worker->ready_tail=last; set_length(worker,worker->ready_len+count);
}
static BeamWorld *fifo_pop_locked(BeamWorker *worker)
{
    BeamWorld *world=worker->ready;
    if(!world) return NULL;
    worker->ready=world->ready_next; if(!worker->ready) worker->ready_tail=NULL;
    world->ready_next=NULL; set_length(worker,worker->ready_len-1); return world;
}
/* Returns whether other worlds were already waiting there. */
static int fifo_push(BeamWorker *worker,BeamWorld *world)
{
    queue_lock(worker);
    int others=worker->ready!=NULL;
    fifo_append_locked(worker,world,world,1);
    queue_unlock(worker); return others;
}
/* Whether any FIFO holds a world: what a parker or a spinner looks at last.
 * Slots don't count: only their own worker takes them, and it empties its
 * slot before it looks elsewhere. */
static int any_queued(BeamEngine *engine)
{
    unsigned workers=started_workers(engine);
    for(unsigned i=0;i<workers;++i) if(queue_length(&engine->workers[i])) return 1;
    return 0;
}
/* The slot first, unless it has had its share while the FIFO waited. */
static BeamWorld *take_local(BeamWorker *self)
{
    queue_lock(self);
    BeamWorld *world=self->next;
    if(world && (self->streak<HANDOFF_STREAK || !self->ready)) { self->next=NULL; ++self->streak; }
    else {
        if(world) { self->next=NULL; fifo_append_locked(self,world,world,1); }
        self->streak=0; world=fifo_pop_locked(self);
    }
    queue_unlock(self); return world;
}
/* Half of another worker's FIFO, oldest first, as OTP's try_steal_task takes
 * half of a victim's run queue. Runs the first and queues the rest here. */
static BeamWorld *steal(BeamEngine *engine,BeamWorker *self)
{
    unsigned workers=started_workers(engine);
    for(unsigned i=1;i<workers;++i) {
        BeamWorker *victim=&engine->workers[(self->index+i)%workers];
        if(victim==self || !queue_length(victim)) continue;
        queue_lock(victim);
        size_t take=(victim->ready_len+1)/2;
        if(!take) { queue_unlock(victim); continue; }
        BeamWorld *first=victim->ready,*last=first;
        for(size_t k=1;k<take;++k) last=last->ready_next;
        victim->ready=last->ready_next; if(!victim->ready) victim->ready_tail=NULL;
        set_length(victim,victim->ready_len-take);
        queue_unlock(victim);
        last->ready_next=NULL;
        BeamWorld *rest=first->ready_next; first->ready_next=NULL;
        if(rest) { queue_lock(self); fifo_append_locked(self,rest,last,take-1); queue_unlock(self); }
        return first;
    }
    return NULL;
}

/* --- Parking and waking. */
static void idle_lock(BeamEngine *engine) { checked(pthread_mutex_lock(&engine->idle_lock)); }
static void idle_unlock(BeamEngine *engine) { checked(pthread_mutex_unlock(&engine->idle_lock)); }
/* Idle mutex held. Wakes a worker wherever it sleeps: its condition variable,
 * or the timer queue if it is the Darwin timekeeper. */
static void signal_worker(BeamEngine *engine,BeamWorker *worker)
{
#if defined(__APPLE__)
    if(worker->in_kevent) {
        struct kevent trigger;
        EV_SET(&trigger,TIMEKEEPER_WAKE,EVFILT_USER,0,NOTE_TRIGGER,0,NULL);
        if(kevent(worker->timer_queue,&trigger,1,NULL,0,NULL)) abort();
        return;
    }
#endif
    (void)engine;
    checked(pthread_cond_signal(&worker->wake));
}
/* Idle mutex held. Off the idle stack, or out of the timekeeper's place. */
static void unpark_locked(BeamEngine *engine,BeamWorker *worker)
{
    if(engine->timekeeper==worker) {
        __atomic_store_n(&engine->timekeeper,NULL,__ATOMIC_SEQ_CST); __atomic_store_n(&engine->timekeeper_until,UINT64_MAX,__ATOMIC_SEQ_CST);
    } else {
        BeamWorker **link=&engine->idle;
        while(*link!=worker) link=&(*link)->idle_next;
        *link=worker->idle_next;
    }
    worker->idle_next=NULL; __atomic_store_n(&worker->parked,0,__ATOMIC_SEQ_CST);
    __atomic_sub_fetch(&engine->idle_count,1,__ATOMIC_SEQ_CST);
}
/* Wakes a parked worker for work it can't otherwise see, unless a worker is
 * already looking for work: that one finds it. The woken worker counts as
 * spinning until it finds work, so a burst wakes workers one at a time, as
 * Go's wakep. With `home`, the work sits on that worker's own queue: wake it
 * if it is parked, and nobody if it isn't, since it takes the work as soon as
 * its current world yields, as OTP wakes only a run queue's own scheduler. */
static void wake_worker(BeamEngine *engine,BeamWorker *home)
{
    full_fence();
    if(!__atomic_load_n(&engine->idle_count,__ATOMIC_SEQ_CST) || __atomic_load_n(&engine->spinning,__ATOMIC_SEQ_CST))
        return;
    if(home && !__atomic_load_n(&home->parked,__ATOMIC_SEQ_CST)) return;
    idle_lock(engine);
    BeamWorker *worker=home?(home->parked?home:NULL):engine->idle?engine->idle:engine->timekeeper;
    if(worker) {
        unpark_locked(engine,worker);
        worker->woken=1; __atomic_add_fetch(&engine->spinning,1,__ATOMIC_SEQ_CST);
        signal_worker(engine,worker);
    }
    idle_unlock(engine);
}
/* Tells a worker to look again even if it is only about to park: for an
 * earlier deadline, or shutdown. */
static void kick_worker(BeamEngine *engine,BeamWorker *worker)
{
    idle_lock(engine);
    worker->kicked=1;
    if(worker->parked) { unpark_locked(engine,worker); signal_worker(engine,worker); }
    idle_unlock(engine);
}
/* A worker that found work stops looking. If it was the last one looking and
 * there is more, the next worker looks. */
static void stop_spinning(BeamEngine *engine,BeamWorker *self,int found)
{
    if(!self->spinning) return;
    self->spinning=0;
    unsigned left=__atomic_sub_fetch(&engine->spinning,1,__ATOMIC_SEQ_CST);
    if(found && !left && any_queued(engine)) wake_worker(engine,NULL);
}

/* --- Counting. `active` is never below the truth: it rises before a world
 * is queued and falls after it stops. Falling to zero with virtual worlds
 * waiting, someone must release one. */
static void active_add(BeamEngine *engine) { __atomic_add_fetch(&engine->active,1,__ATOMIC_SEQ_CST); }
static void active_drop(BeamEngine *engine)
{
    if(__atomic_sub_fetch(&engine->active,1,__ATOMIC_SEQ_CST)) return;
    if(__atomic_load_n(&engine->virtual_count,__ATOMIC_SEQ_CST)) { hint_work(engine); wake_worker(engine,NULL); }
}
/* A freeze waits for every busy flag. A worker sets its flag and then checks
 * for a freeze, which counts itself and then checks the flags: one of the two
 * always sees the other. */
static int any_busy(BeamEngine *engine)
{
    unsigned workers=started_workers(engine);
    for(unsigned i=0;i<workers;++i) if(__atomic_load_n(&engine->workers[i].busy,__ATOMIC_SEQ_CST)) return 1;
    return 0;
}
static void end_busy(BeamEngine *engine,BeamWorker *self)
{
    __atomic_store_n(&self->busy,0,__ATOMIC_SEQ_CST); full_fence();
    if(!frozen(engine)) return;
    BeamEngineLock lock=beam_engine_lock(engine);
    checked(pthread_cond_broadcast(&engine->quiet));
    beam_engine_unlock(engine,lock);
}
static int begin_busy(BeamEngine *engine,BeamWorker *self)
{
    __atomic_store_n(&self->busy,1,__ATOMIC_SEQ_CST); full_fence();
    if(!frozen(engine)) return 1;
    end_busy(engine,self); return 0;
}

/* --- Making a world ready. */
/* `world` has just become QUEUED. A world woken by the world this worker runs
 * goes in this worker's slot: talking worlds share a core. Any other goes to
 * its home worker's FIFO, and a parked worker wakes for it. */
static void push_ready(BeamEngine *engine,BeamWorld *world)
{
    BeamWorker *self=current_worker;
    if(self && self->engine==engine) {
        queue_lock(self);
        BeamWorld *displaced=self->next; self->next=world;
        if(displaced) fifo_append_locked(self,displaced,displaced,1);
        queue_unlock(self);
        if(displaced) wake_worker(engine,NULL);
        return;
    }
    BeamWorker *home=__atomic_load_n(&world->home,__ATOMIC_RELAXED);
    if(!home) {
        unsigned workers=started_workers(engine);
        home=&engine->workers[workers?__atomic_fetch_add(&engine->next_home,1,__ATOMIC_RELAXED)%workers:0];
    }
    /* Others already wait there: anyone may take some. */
    if(fifo_push(home,world)) wake_worker(engine,NULL);
    else wake_worker(engine,home);
}
static void heap_remove(BeamWorker *,BeamWorld *);
/* A world waiting on a deadline (under its heap owner's queue lock) or on
 * virtual time (under the Engine mutex) moves to a queue. Returns whether it
 * did; if not, its state moved on meanwhile. */
static int schedule_waiting(BeamEngine *engine,BeamWorld *world,int state)
{
    int moved=0;
    if(state==BEAM_SCHED_TIMED) {
        BeamWorker *owner=__atomic_load_n(&world->timed_on,__ATOMIC_ACQUIRE);
        queue_lock(owner);
        if(sched_load(world)==BEAM_SCHED_TIMED && __atomic_load_n(&world->timed_on,__ATOMIC_ACQUIRE)==owner) {
            /* Woken before its deadline: it runs now and finds its next deadline then. */
            heap_remove(owner,world); active_add(engine); sched_set(world,BEAM_SCHED_QUEUED); moved=1;
        }
        queue_unlock(owner);
    } else {
        BeamEngineLock lock=beam_engine_lock(engine);
        if(sched_load(world)==BEAM_SCHED_VIRTUAL) { active_add(engine); sched_set(world,BEAM_SCHED_QUEUED); moved=1; }
        beam_engine_unlock(engine,lock);
    }
    if(moved) push_ready(engine,world);
    return moved;
}
void beam_world_schedule(BeamWorld *world)
{
    BeamEngine *engine=world->engine;
    int state=sched_load(world);
    for(;;) {
        if(state&(BEAM_SCHED_UNLINKED|BEAM_SCHED_QUEUED)) return;
        if(state&BEAM_SCHED_RUNNING) {
            /* Its worker requeues it. */
            if(state&BEAM_SCHED_WOKEN || sched_swap(world,&state,state|BEAM_SCHED_WOKEN)) return;
            continue;
        }
        if(state&(BEAM_SCHED_TIMED|BEAM_SCHED_VIRTUAL)) {
            if(schedule_waiting(engine,world,state)) return;
            state=sched_load(world); continue;
        }
        active_add(engine);
        if(sched_swap(world,&state,BEAM_SCHED_QUEUED)) { push_ready(engine,world); return; }
        active_drop(engine);
    }
}
/* --- Deadline heaps: one per worker, a binary min-heap of worlds by wake_at,
 * under the worker's queue lock, as OTP keeps a timer wheel per scheduler.
 * One parked worker, the timekeeper, sleeps until the earliest deadline over
 * all of them; a busy worker releases its own between quanta. */
int beam_engine_reserve_world_locked(BeamEngine *engine)
{
    size_t needed=engine->timed_reserved+1;
    for(unsigned i=0;i<engine->worker_count;++i) {
        BeamWorker *worker=&engine->workers[i];
        if(worker->timed_capacity>=needed) continue;
        size_t capacity=worker->timed_capacity?worker->timed_capacity*2:16;
        void *memory;
        if(capacity>SIZE_MAX/sizeof(BeamWorld *) ||
           beam_alloc_domain_allocate(engine->domain,capacity*sizeof(BeamWorld *),&memory)!=BEAM_ALLOC_OK) return 0;
        queue_lock(worker);
        BeamWorld **old=worker->timed;
        if(worker->timed_count) memcpy(memory,old,worker->timed_count*sizeof(BeamWorld *));
        worker->timed=memory; worker->timed_capacity=capacity;
        queue_unlock(worker);
        if(old) beam_release(engine->domain,old);
    }
    ++engine->timed_reserved; return 1;
}
void beam_engine_unreserve_world_locked(BeamEngine *engine)
{
    if(!engine->timed_reserved) abort();
    if(--engine->timed_reserved) return;
    /* With no worlds left the heaps go too, so the Engine's memory balances. */
    for(unsigned i=0;i<engine->worker_count;++i) {
        BeamWorker *worker=&engine->workers[i];
        queue_lock(worker);
        if(worker->timed_count) abort();
        BeamWorld **old=worker->timed; worker->timed=NULL; worker->timed_capacity=0;
        queue_unlock(worker);
        if(old) beam_release(engine->domain,old);
    }
}
static void heap_set(BeamWorker *worker,size_t index,BeamWorld *world)
{ worker->timed[index]=world; world->timed_index=index; }
static void heap_up(BeamWorker *worker,size_t index)
{
    BeamWorld *world=worker->timed[index];
    while(index) {
        size_t parent=(index-1)/2;
        if(worker->timed[parent]->wake_at<=world->wake_at) break;
        heap_set(worker,index,worker->timed[parent]); index=parent;
    }
    heap_set(worker,index,world);
}
static void heap_down(BeamWorker *worker,size_t index)
{
    BeamWorld *world=worker->timed[index];
    for(;;) {
        size_t child=index*2+1;
        if(child>=worker->timed_count) break;
        if(child+1<worker->timed_count && worker->timed[child+1]->wake_at<worker->timed[child]->wake_at) ++child;
        if(worker->timed[child]->wake_at>=world->wake_at) break;
        heap_set(worker,index,worker->timed[child]); index=child;
    }
    heap_set(worker,index,world);
}
static void publish_deadline(BeamWorker *worker)
{
    __atomic_store_n(&worker->next_deadline,worker->timed_count?worker->timed[0]->wake_at:UINT64_MAX,__ATOMIC_SEQ_CST);
}
static void heap_remove(BeamWorker *worker,BeamWorld *world)
{
    size_t index=world->timed_index;
    BeamWorld *last=worker->timed[--worker->timed_count];
    if(last!=world) {
        heap_set(worker,index,last);
        heap_up(worker,index); heap_down(worker,last->timed_index);
    }
    publish_deadline(worker);
}
static void heap_add(BeamWorker *worker,BeamWorld *world,uint64_t wake_at)
{
    if(worker->timed_count==worker->timed_capacity) abort(); /* reserved per world */
    world->wake_at=wake_at;
    heap_set(worker,worker->timed_count++,world); heap_up(worker,world->timed_index);
    publish_deadline(worker);
}
/* The earliest deadline over every worker's heap. */
static uint64_t earliest_deadline(BeamEngine *engine)
{
    uint64_t earliest=UINT64_MAX;
    unsigned workers=started_workers(engine);
    for(unsigned i=0;i<workers;++i) {
        uint64_t next=__atomic_load_n(&engine->workers[i].next_deadline,__ATOMIC_SEQ_CST);
        if(next<earliest) earliest=next;
    }
    return earliest;
}
/* A worker just published `wake_at`. The timekeeper sleeps until the earliest
 * deadline; tell it about an earlier one. Without a timekeeper, a parked
 * worker becomes one. The timekeeper registers and then reads the deadlines,
 * so one of the two sees the other. */
static void note_deadline(BeamEngine *engine,uint64_t wake_at)
{
    full_fence();
    uint64_t until=__atomic_load_n(&engine->timekeeper_until,__ATOMIC_SEQ_CST);
    if(until!=UINT64_MAX) {
        if(until>=TIMER_SLACK_NS && wake_at<until-TIMER_SLACK_NS) {
            idle_lock(engine);
            BeamWorker *keeper=engine->timekeeper;
            if(keeper) { keeper->kicked=1; unpark_locked(engine,keeper); signal_worker(engine,keeper); }
            idle_unlock(engine);
        }
        return;
    }
    wake_worker(engine,NULL);
}
/* Queue lock held. Moves the worker's due worlds to its own FIFO. */
static size_t release_due_locked(BeamEngine *engine,BeamWorker *worker,uint64_t now)
{
    BeamWorld *first=NULL,*last=NULL; size_t released=0;
    while(worker->timed_count && worker->timed[0]->wake_at<=now) {
        BeamWorld *world=worker->timed[0];
        heap_remove(worker,world); active_add(engine); sched_set(world,BEAM_SCHED_QUEUED);
        world->ready_next=NULL;
        if(last) last->ready_next=world; else first=world;
        last=world; ++released;
    }
    if(released) fifo_append_locked(worker,first,last,released);
    return released;
}
/* Between worlds: this worker's own due deadlines, if any. */
static void release_if_due(BeamEngine *engine,BeamWorker *self)
{
    uint64_t next=__atomic_load_n(&self->next_deadline,__ATOMIC_ACQUIRE),now;
    if(next==UINT64_MAX || next>(now=beam_monotonic_ns())) return;
    queue_lock(self); size_t released=release_due_locked(engine,self,now); queue_unlock(self);
    if(released>1) wake_worker(engine,NULL); /* this worker takes one; others steal the rest */
}
/* The timekeeper's sweep, and any idle worker's: every worker's due worlds go
 * to that worker's FIFO, and a parked worker wakes for them. */
static int release_all_due(BeamEngine *engine,BeamWorker *self)
{
    unsigned workers=started_workers(engine); uint64_t now=0; int found=0;
    for(unsigned i=0;i<workers;++i) {
        BeamWorker *worker=&engine->workers[i];
        uint64_t next=__atomic_load_n(&worker->next_deadline,__ATOMIC_ACQUIRE);
        if(next==UINT64_MAX) continue;
        if(!now) now=beam_monotonic_ns();
        if(next>now) continue;
        queue_lock(worker); size_t released=release_due_locked(engine,worker,now); queue_unlock(worker);
        if(!released) continue;
        found=1;
        if(worker!=self || released>1) wake_worker(engine,worker==self?NULL:worker);
    }
    return found;
}
static void add_virtual(BeamEngine *engine,BeamWorld *world)
{
    if(world->in_virtual) return; /* a stale entry keeps its place */
    world->in_virtual=1; world->virtual_next=NULL;
    if(engine->virtual_tail) engine->virtual_tail->virtual_next=world; else engine->virtual_head=world;
    engine->virtual_tail=world;
    __atomic_add_fetch(&engine->virtual_count,1,__ATOMIC_SEQ_CST);
}
static void virtual_unlink(BeamEngine *engine,BeamWorld *world,BeamWorld *previous)
{
    if(previous) previous->virtual_next=world->virtual_next; else engine->virtual_head=world->virtual_next;
    if(engine->virtual_tail==world) engine->virtual_tail=previous;
    world->virtual_next=NULL; world->in_virtual=0;
    __atomic_sub_fetch(&engine->virtual_count,1,__ATOMIC_SEQ_CST);
}
/* Engine mutex held. Virtual time moves only while the whole Engine is idle:
 * one waiting world at a time, when no world is queued or running. */
static int release_virtual(BeamEngine *engine,BeamWorker *self)
{
    if(__atomic_load_n(&engine->active,__ATOMIC_SEQ_CST)) return 0;
    while(engine->virtual_head) {
        BeamWorld *world=engine->virtual_head;
        virtual_unlink(engine,world,NULL);
        /* A message may have scheduled it meanwhile: the entry was stale. */
        if(sched_load(world)!=BEAM_SCHED_VIRTUAL) continue;
        active_add(engine); sched_set(world,BEAM_SCHED_QUEUED);
        fifo_push(self,world); return 1;
    }
    return 0;
}
/* Engine mutex held: no worker can take the world after this. Returns whether
 * the caller frees it; a worker that holds it, queued or running, frees it
 * instead, so no queue is searched. */
int beam_world_unlink_locked(BeamWorld *world)
{
    BeamEngine *engine=world->engine; BeamWorld **link;
    for(link=&engine->worlds;*link && *link!=world;link=&(*link)->next) {}
    if(!*link) abort();
    *link=world->next;
    int state=sched_load(world);
    for(;;) {
        if(state&BEAM_SCHED_TIMED) {
            BeamWorker *owner=__atomic_load_n(&world->timed_on,__ATOMIC_ACQUIRE);
            queue_lock(owner);
            int removed=sched_load(world)==BEAM_SCHED_TIMED && __atomic_load_n(&world->timed_on,__ATOMIC_ACQUIRE)==owner;
            if(removed) { heap_remove(owner,world); sched_set(world,BEAM_SCHED_UNLINKED); }
            queue_unlock(owner);
            if(removed) break;
            state=sched_load(world); continue;
        }
        if(sched_swap(world,&state,state|BEAM_SCHED_UNLINKED)) break;
    }
    if(world->in_virtual) {
        BeamWorld *previous=NULL;
        for(BeamWorld *entry=engine->virtual_head;entry!=world;entry=entry->virtual_next) previous=entry;
        virtual_unlink(engine,world,previous);
    }
    beam_engine_unreserve_world_locked(engine);
    world->unlinked=1;
    return !(state&(BEAM_SCHED_QUEUED|BEAM_SCHED_RUNNING));
}
/* World lock held. The earliest real deadline among its timers and the
 * receive timeouts its processes wait on. */
static int world_deadline(BeamWorld *world,uint64_t *out)
{
    int found=beam_timer_world_next_deadline(world,out);
    for(BeamTask *task=world->tasks;task;task=task->next) {
        BeamProcess *process=task->process;
        if(task->status==BEAM_TASK_PENDING && process && process->waiting &&
           (process->flags&F_INSLPQUEUE) && (!found || process->receive_deadline<*out)) {
            *out=process->receive_deadline; found=1;
        }
    }
    return found;
}
static WorldState world_state(BeamWorld *world,uint64_t *wake_at)
{
    if(world->phase==BEAM_WORLD_STOPPING || beam_world_inbox_pending(world)) return WORLD_READY;
    if(runnable(world->tasks,world->cursor)) return WORLD_READY;
    if(!world->timers && !sleeps_until_deadline(world->tasks)) return WORLD_IDLE;
    /* Manual virtual time moves only on advance_time, which schedules the world. */
    if(world->virtual_time) return world->virtual_auto_advance?WORLD_VIRTUAL:WORLD_IDLE;
    return world_deadline(world,wake_at)?WORLD_TIMED:WORLD_IDLE;
}
/* World lock held. Runs up to a quantum of slices, round-robin over its tasks,
 * and yields early when host control is waiting for the lock. */
static WorldState run_world(BeamEngine *engine,BeamWorld *world,uint64_t *wake_at)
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
    return world_state(world,wake_at);
}
/* The world is gone and this worker held it last: it frees it. The Engine
 * mutex comes after whoever unlinked it let go of its lock. */
static void free_orphan(BeamEngine *engine,BeamWorld *world)
{
    sched_set(world,BEAM_SCHED_UNLINKED);
    BeamEngineLock lock=beam_engine_lock(engine);
    beam_world_destroy_locked(world);
    beam_engine_unlock(engine,lock);
    active_drop(engine);
}
/* After a quantum: the back of this worker's FIFO if it has more to do (not
 * the slot: a world that used its quantum doesn't go ahead of the others),
 * the deadline heap or the virtual FIFO if it waits, or nowhere. */
static void give_back(BeamEngine *engine,BeamWorker *self,BeamWorld *world,WorldState state,uint64_t wake_at)
{
    int current=sched_load(world);
    for(;;) {
        if(current&BEAM_SCHED_UNLINKED) { free_orphan(engine,world); return; }
        if(state==WORLD_READY || (current&BEAM_SCHED_WOKEN)) {
            if(!sched_swap(world,&current,BEAM_SCHED_QUEUED)) continue;
            if(fifo_push(self,world)) wake_worker(engine,NULL); /* others wait: one may be stolen */
            return;
        }
        if(state==WORLD_IDLE) {
            if(!sched_swap(world,&current,0)) continue;
            active_drop(engine); return;
        }
        if(state==WORLD_TIMED) {
            /* Into this worker's own heap. Published before the state, so
             * whoever sees TIMED finds the heap. */
            __atomic_store_n(&world->timed_on,self,__ATOMIC_RELEASE);
            queue_lock(self);
            int moved=sched_swap(world,&current,BEAM_SCHED_TIMED);
            if(moved) heap_add(self,world,wake_at);
            queue_unlock(self);
            if(!moved) continue;
            active_drop(engine); note_deadline(engine,wake_at); return;
        }
        BeamEngineLock lock=beam_engine_lock(engine);
        int moved=sched_swap(world,&current,BEAM_SCHED_VIRTUAL);
        if(moved) add_virtual(engine,world);
        beam_engine_unlock(engine,lock);
        if(moved) { active_drop(engine); return; }
    }
}
/* Runs one quantum of a world taken from a queue. In a serial Engine the world
 * lock is the Engine mutex. */
static void run(BeamEngine *engine,BeamWorker *self,BeamWorld *world)
{
    int previous=sched_load(world);
    while(!sched_swap(world,&previous,(previous&~BEAM_SCHED_QUEUED)|BEAM_SCHED_RUNNING)) {}
    if(previous&BEAM_SCHED_UNLINKED) { free_orphan(engine,world); return; }
    __atomic_store_n(&world->home,self,__ATOMIC_RELAXED);
    BeamEngineLock held={NULL,0};
    if(engine->serial) held=beam_engine_lock(engine);
    else {
        /* Host control first. A world it is waiting for ended its quantum
         * early; retaking the lock now would win against the host every time,
         * since mutexes are not fair. The host holds it only for an operation. */
        while(__atomic_load_n(&world->host_waiting,__ATOMIC_ACQUIRE)) sched_yield();
        checked(pthread_mutex_lock(&world->mutex));
    }
    uint64_t wake_at=0;
    WorldState state=sched_load(world)&BEAM_SCHED_UNLINKED?WORLD_IDLE:run_world(engine,world,&wake_at);
    if(engine->serial) beam_engine_unlock(engine,held);
    else checked(pthread_mutex_unlock(&world->mutex));
    give_back(engine,self,world,state,wake_at);
}
/* Shutdown, after every worker has stopped: worlds unlinked while queued that
 * no worker took. Nothing else can be queued, since no world is left. */
static void free_unrun_orphans(BeamEngine *engine)
{
    BeamEngineLock lock=beam_engine_lock(engine);
    for(unsigned i=0;i<engine->worker_count;++i) {
        BeamWorker *worker=&engine->workers[i];
        BeamWorld *world=worker->next; worker->next=NULL;
        if(!world) world=fifo_pop_locked(worker);
        while(world) {
            if(!(sched_load(world)&BEAM_SCHED_UNLINKED)) abort();
            sched_set(world,BEAM_SCHED_UNLINKED); beam_world_destroy_locked(world);
            world=fifo_pop_locked(worker);
        }
    }
    beam_engine_unlock(engine,lock);
}
/* Raw component tasks belong to no world; they run under the Engine mutex. */
static int step_raw(BeamEngine *engine)
{
    BeamTask *task=runnable(engine->tasks,engine->cursor);
    if(!task) return 0;
    engine->cursor=task->next?task->next:engine->tasks;
    step(task); return 1;
}
/* The earliest deadline a raw task waits on; only component tests use them. */
static int raw_deadline(const BeamEngine *engine,uint64_t *out)
{
    int found=0;
    for(const BeamTask *task=engine->tasks;task;task=task->next)
        if(task->status==BEAM_TASK_PENDING && task->process->waiting && (task->process->flags&F_INSLPQUEUE) &&
           (!found || task->process->receive_deadline<*out)) { *out=task->process->receive_deadline; found=1; }
    return found;
}
/* Finding work outside the run queues: due deadlines in any worker's heap,
 * then, under the Engine mutex, virtual time and raw component tasks. That
 * mutex is a serial Engine's world lock, which a host holds between calls, so
 * an Engine with neither never takes it here. */
static int idle_work(BeamEngine *engine,BeamWorker *self)
{
    if(frozen(engine) || release_all_due(engine,self)) return 1;
    if(!__atomic_load_n(&engine->virtual_count,__ATOMIC_SEQ_CST) && !__atomic_load_n(&engine->raw_tasks,__ATOMIC_SEQ_CST))
        return 0;
    BeamEngineLock lock=beam_engine_lock(engine);
    int found=frozen(engine) || release_virtual(engine,self);
    if(!found && step_raw(engine)) {
        beam_engine_unlock(engine,lock);
        sched_yield(); /* host control gets an opportunity between bounded chunks */
        return 1;
    }
    beam_engine_unlock(engine,lock); return found;
}
static void wait_thaw(BeamEngine *engine)
{
    BeamEngineLock lock=beam_engine_lock(engine);
    while(frozen(engine) && !stopping(engine)) checked(pthread_cond_wait(&engine->wake,&engine->mutex));
    beam_engine_unlock(engine,lock);
}
static inline void cpu_relax(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}
/* One worker at a time looks for work for up to SPIN_NS before it parks, as
 * OTP's schedulers do, so work that follows within microseconds costs no
 * wakeup; a worker just woken is already looking. Deadlines are the
 * timekeeper's. Returns whether work showed up, rechecked after it stops
 * counting as spinning: work queued meanwhile saw a spinner and woke nobody. */
static int spin(BeamEngine *engine,BeamWorker *self,unsigned hint)
{
    if(!self->spinning) {
        unsigned spinners=__atomic_load_n(&engine->spinning,__ATOMIC_SEQ_CST);
        if(spinners>=MAX_SPINNERS ||
           !__atomic_compare_exchange_n(&engine->spinning,&spinners,spinners+1,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST))
            return 0;
        self->spinning=1;
    }
    uint64_t start=beam_monotonic_ns(),now=start;
    while(now-start<SPIN_NS) {
        if(any_queued(engine) || work_hint(engine)!=hint || stopping(engine)) return 1;
        for(int i=0;i<16;++i) cpu_relax();
        now=beam_monotonic_ns();
    }
    stop_spinning(engine,self,0);
    full_fence();
    return any_queued(engine) || work_hint(engine)!=hint;
}
/* Nothing to run. With deadlines pending and no timekeeper, this worker sleeps
 * until the earliest, plus slack; otherwise it parks until someone gives it
 * work. It registers first and then looks once more, at the queues and the
 * deadlines: work queued, or a deadline published, before it registered saw
 * nobody parked. */
static void park(BeamEngine *engine,BeamWorker *self,unsigned hint)
{
    uint64_t until=earliest_deadline(engine),raw=0;
    if(__atomic_load_n(&engine->raw_tasks,__ATOMIC_SEQ_CST)) {
        BeamEngineLock lock=beam_engine_lock(engine);
        if(raw_deadline(engine,&raw) && raw<until) until=raw;
        beam_engine_unlock(engine,lock);
    }
    if(until<UINT64_MAX-TIMER_SLACK_NS) until+=TIMER_SLACK_NS;
    idle_lock(engine);
    int sleep=!self->kicked && !stopping(engine);
    int keeper=sleep && until!=UINT64_MAX && !engine->timekeeper,on_queue=0;
#if defined(__APPLE__)
    on_queue=keeper && self->timer_queue>=0;
#endif
    if(sleep) {
        __atomic_store_n(&self->parked,1,__ATOMIC_SEQ_CST); self->in_kevent=on_queue;
        if(keeper) { __atomic_store_n(&engine->timekeeper,self,__ATOMIC_SEQ_CST); __atomic_store_n(&engine->timekeeper_until,until,__ATOMIC_SEQ_CST); }
        else { self->idle_next=engine->idle; engine->idle=self; }
        __atomic_add_fetch(&engine->idle_count,1,__ATOMIC_SEQ_CST);
    }
    idle_unlock(engine);
    if(sleep) {
        full_fence();
        uint64_t earliest=earliest_deadline(engine);
        if(any_queued(engine) || work_hint(engine)!=hint) sleep=0;
        /* A deadline earlier than this sleep, or one with nobody to keep it. */
        else if(keeper?until>=TIMER_SLACK_NS && earliest<until-TIMER_SLACK_NS:
                earliest!=UINT64_MAX && !__atomic_load_n(&engine->timekeeper,__ATOMIC_SEQ_CST)) sleep=0;
    }
    if(sleep) {
#if defined(__APPLE__)
        if(on_queue) {
            uint64_t now=beam_monotonic_ns();
            if(now<until) {
                /* A wake posted meanwhile stays pending on the queue: none is lost. */
                struct kevent deadline,event;
                EV_SET(&deadline,TIMEKEEPER_DEADLINE,EVFILT_TIMER,EV_ADD|EV_ONESHOT,
                       NOTE_CRITICAL|NOTE_NSECONDS,(intptr_t)(until-now),NULL);
                int events=kevent(self->timer_queue,&deadline,1,&event,1,NULL);
                if(events<0 && errno!=EINTR) abort();
            }
        }
#endif
        idle_lock(engine);
        while(!on_queue && self->parked && !stopping(engine)) {
            if(!keeper) checked(pthread_cond_wait(&self->wake,&engine->idle_lock));
            else if(beam_cond_wait_until(&self->wake,&engine->idle_lock,until)==ETIMEDOUT) break;
        }
        idle_unlock(engine);
    }
    idle_lock(engine);
    if(self->parked) unpark_locked(engine,self);
    self->in_kevent=0; self->kicked=0;
    if(self->woken) { self->woken=0; self->spinning=1; } /* a waker counted it as looking */
    idle_unlock(engine);
}
static void *worker_main(void *context)
{
    BeamWorker *self=context; BeamEngine *engine=self->engine;
    current_worker=self;
    while(!stopping(engine)) {
        if(frozen(engine)) { wait_thaw(engine); continue; }
        release_if_due(engine,self);
        if(!begin_busy(engine,self)) continue;
        BeamWorld *world=take_local(self);
        if(!world) world=steal(engine,self);
        if(world) {
            stop_spinning(engine,self,1);
            run(engine,self,world);
            end_busy(engine,self);
            /* The serial world lock is the Engine mutex: let host control in
             * between bounded chunks, as the single worker always did. */
            if(engine->serial) sched_yield();
            continue;
        }
        end_busy(engine,self);
        unsigned hint=work_hint(engine);
        if(idle_work(engine,self)) continue;
        /* Spin first: work that arrives within microseconds costs no wakeup.
         * Park only when a spin saw nothing. */
        if(spin(engine,self,hint)) continue;
        park(engine,self,hint);
    }
    stop_spinning(engine,self,0);
    current_worker=NULL;
    return NULL;
}
/* Engine mutex held. Workers start with the first task, as the single lazy
 * worker did; a partial start still runs, on fewer threads. */
static int start_workers(BeamEngine *engine)
{
    if(engine->worker_started) return 1;
    unsigned started=engine->workers_started;
    while(started<engine->worker_count) {
        BeamWorker *worker=&engine->workers[started];
        if(beam_cond_init_monotonic(&worker->wake)) break;
        worker->timer_queue=-1;
#if defined(__APPLE__)
        /* Without the queue the timekeeper falls back to its condition variable. */
        worker->timer_queue=kqueue();
        if(worker->timer_queue>=0) {
            struct kevent wake;
            EV_SET(&wake,TIMEKEEPER_WAKE,EVFILT_USER,EV_ADD|EV_CLEAR,0,0,NULL);
            if(kevent(worker->timer_queue,&wake,1,NULL,0,NULL)) { close(worker->timer_queue); worker->timer_queue=-1; }
        }
#endif
        if(pthread_create(&worker->thread,NULL,worker_main,worker)) {
#if defined(__APPLE__)
            if(worker->timer_queue>=0) close(worker->timer_queue);
#endif
            checked(pthread_cond_destroy(&worker->wake)); break;
        }
        __atomic_store_n(&engine->workers_started,++started,__ATOMIC_RELEASE);
    }
    if(!started) return 0;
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
        __atomic_add_fetch(&engine->raw_tasks,1,__ATOMIC_SEQ_CST);
        hint_work(engine); wake_worker(engine,NULL);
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
    if(!task->world) __atomic_sub_fetch(&engine->raw_tasks,1,__ATOMIC_SEQ_CST);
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
