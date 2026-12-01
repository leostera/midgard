/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * C-owned world/admission/completion state over the real loader and worker.
 */
#include "world_internal.h"
#include "native_internal.h"
#include <errno.h>
#include "timer.h"
#include "binary.h"
#include "bit_copy.h"
#include "work_budget_internal.h"
#include "message.h"

static BeamWorldStatus code_status(BeamCodeStatus status)
{
    switch(status) {
    case BEAM_CODE_OK: return BEAM_WORLD_OK;
    case BEAM_CODE_NO_MEMORY: return BEAM_WORLD_NO_MEMORY;
    case BEAM_CODE_FORMAT: return BEAM_WORLD_BAD_BEAM;
    case BEAM_CODE_LIMIT: return BEAM_WORLD_LIMIT;
    case BEAM_CODE_UNSUPPORTED: case BEAM_CODE_UNRESOLVED: return BEAM_WORLD_UNSUPPORTED;
    case BEAM_CODE_NOT_FOUND: return BEAM_WORLD_NOT_FOUND;
    case BEAM_CODE_CLOSED: return BEAM_WORLD_CLOSED;
    case BEAM_CODE_EXISTS: case BEAM_CODE_BUSY: return BEAM_WORLD_INVALID_STATE;
    default: return BEAM_WORLD_INVALID;
    }
}
static int closed(const BeamWorld *world) { return world->phase>=BEAM_WORLD_STOPPING; }
static int engine_allocate(BeamEngine *engine,size_t size,void **out)
{
    BeamEngineLock lock=beam_engine_lock(engine);
    int ok=beam_alloc_domain_allocate(engine->domain,size,out)==BEAM_ALLOC_OK;
    beam_engine_unlock(engine,lock); return ok;
}
static void engine_release(BeamEngine *engine,void *memory)
{
    BeamEngineLock lock=beam_engine_lock(engine);
    beam_release(engine->domain,memory);
    beam_engine_unlock(engine,lock);
}
/* --- Host control. Every public operation on a world holds its lock: the
 * world mutex, or the Engine mutex when the Engine is serial. Inside a host
 * freeze (beam_engine_enter) nothing runs, so no lock is taken. */
typedef struct { BeamEngineLock engine; int mutex, borrow; } WorldGuard;
static WorldGuard world_enter(BeamWorld *world)
{
    BeamEngine *engine=world->engine; WorldGuard guard={{NULL,0},0,world->control_borrow};
    if(engine->serial || beam_engine_held(engine)) guard.engine=beam_engine_lock(engine);
    else {
        /* Like V8's RequestInterrupt: a running worker ends its quantum early. */
        __atomic_add_fetch(&world->host_waiting,1,__ATOMIC_ACQ_REL);
        beam_mutex_lock(&world->mutex);
        __atomic_sub_fetch(&world->host_waiting,1,__ATOMIC_ACQ_REL);
        guard.mutex=1;
    }
    world->control_borrow=1; return guard;
}
/* The world may be freed here, so callers never touch it afterwards. */
static void world_leave(BeamWorld *world,WorldGuard guard)
{
    BeamEngine *engine=world->engine;
    world->control_borrow=guard.borrow;
    if(!world->dead) {
        if(guard.mutex) beam_mutex_unlock(&world->mutex);
        beam_engine_unlock(engine,guard.engine); return;
    }
    BeamEngineLock lock=beam_engine_lock(engine);
    int destroy=beam_world_unlink_locked(world);
    if(guard.mutex) beam_mutex_unlock(&world->mutex);
    if(destroy) beam_world_destroy_locked(world);
    int detached=!engine->control_borrow && beam_engine_is_detached(engine);
    beam_engine_unlock(engine,lock); beam_engine_unlock(engine,guard.engine);
    if(detached) beam_engine_release_detached(engine);
}
/* World lock held through guard. Sleeps on `settled` until `done` holds or
 * deadline_ns passes, letting go of the lock (and the host borrow) meanwhile.
 * Inside a host freeze nothing runs and the lock is not ours to drop, so it
 * returns at once. */
static void world_sleep_until(BeamWorld *world,WorldGuard guard,int (*done)(const void *),
                              const void *subject,uint64_t deadline_ns)
{
    BeamEngine *engine=world->engine;
    BeamMutex *mutex=guard.mutex?&world->mutex:
        (engine->serial && guard.engine.locked && !engine->control_borrow)?&engine->mutex:NULL;
    if(!mutex) return;
    while(!done(subject)) {
        ++world->host_sleepers; world->control_borrow=guard.borrow;
#if defined(BEAM_HOST_DRIVEN)
        /* No worker to wait for: the host is the worker. When nothing can run,
         * nothing settles before a deadline this thread would have to sleep
         * until, so the wait ends as if it timed out. */
        int status=beam_monotonic_ns()<deadline_ns && beam_executor_run_inline(engine)?0:BEAM_TIMED_OUT;
#else
        int status=beam_cond_wait_until(&world->settled,mutex,deadline_ns);
#endif
        world->control_borrow=1; --world->host_sleepers;
        if(status==BEAM_TIMED_OUT) return;
    }
}
/* A worker announces what it settled once it lets go of the lock (RFD0004).
 * What settles inside host control, such as a cancel that finishes a call or
 * a stop that reclaims at once, isn't announced: the host polls after it. */
static void settle(BeamWorld *world)
{
    if(world->host_sleepers) beam_cond_broadcast(&world->settled);
    if(!beam_world_host_borrowed(world)) beam_engine_mark_settled(world->engine);
}
int beam_world_host_borrowed(const BeamWorld *world)
{ return world->control_borrow || world->engine->control_borrow; }
/* --- Inboxes: how other worlds reach this one (see world_internal.h). */
static void inbox_lock(BeamWorldInbox *inbox) { beam_mutex_lock(&inbox->mutex); }
static void inbox_unlock(BeamWorldInbox *inbox) { beam_mutex_unlock(&inbox->mutex); }
/* Inbox mutex held, or the inbox has no other user. */
static void free_messages_locked(BeamWorldInbox *inbox,BeamInboxMessage *message)
{
    while(message) {
        BeamInboxMessage *next=message->next;
        if(beam_alloc_domain_release_owned(&inbox->messages,message)!=BEAM_ALLOC_OK) abort();
        message=next;
    }
}
static void free_messages(BeamWorldInbox *inbox,BeamInboxMessage *messages)
{
    if(!messages) return;
    inbox_lock(inbox); free_messages_locked(inbox,messages); inbox_unlock(inbox);
}
static BeamWorldInbox *inbox_create(BeamEngine *engine,BeamWorld *world)
{
    void *memory;
    BeamEngineLock lock=beam_engine_lock(engine);
    if(beam_alloc_domain_allocate(engine->domain,sizeof(BeamWorldInbox),&memory)!=BEAM_ALLOC_OK) {
        beam_engine_unlock(engine,lock); return NULL;
    }
    BeamWorldInbox *inbox=memory; memset(inbox,0,sizeof(*inbox));
    if(beam_alloc_scope_init(engine->domain,&inbox->messages,SIZE_MAX)!=BEAM_ALLOC_OK) {
        beam_release(engine->domain,inbox); beam_engine_unlock(engine,lock); return NULL;
    }
    if(beam_mutex_init(&inbox->mutex)) {
        if(beam_alloc_domain_destroy(&inbox->messages)!=BEAM_ALLOC_OK) abort();
        beam_release(engine->domain,inbox); beam_engine_unlock(engine,lock); return NULL;
    }
    beam_engine_unlock(engine,lock);
    inbox->world=world; inbox->references=1; return inbox;
}
/* Engine mutex held. */
static void inbox_release_locked(BeamEngine *engine,BeamWorldInbox *inbox)
{
    if(!inbox->references) abort();
    if(--inbox->references) return;
    free_messages_locked(inbox,inbox->head); inbox->head=inbox->tail=NULL;
    if(beam_alloc_domain_destroy(&inbox->messages)!=BEAM_ALLOC_OK) abort();
    while(inbox->exports) { BeamWorldExport *next=inbox->exports->next; beam_release(engine->domain,inbox->exports); inbox->exports=next; }
    beam_mutex_destroy(&inbox->mutex);
    beam_release(engine->domain,inbox);
}
/* Stopping refuses new messages and drops queued ones; senders now see an
 * unregistered name, and never touch this world again. The world lets go of
 * its inbox, so a stopped world keeps only its control record; bindings to it
 * keep the inbox until they go. */
static void inbox_close(BeamWorld *world)
{
    BeamWorldInbox *inbox=world->inbox;
    inbox_lock(inbox);
    free_messages_locked(inbox,inbox->head);
    inbox->world=NULL; inbox->head=inbox->tail=NULL; inbox->bytes=0;
    inbox_unlock(inbox);
    BeamEngineLock lock=beam_engine_lock(world->engine);
    inbox_release_locked(world->engine,inbox);
    beam_engine_unlock(world->engine,lock);
    world->inbox=NULL;
}
int beam_world_inbox_registered(BeamWorldInbox *inbox,Eterm exposed,Uint *cost)
{
    int registered=0;
    inbox_lock(inbox);
    if(inbox->world)
        for(const BeamWorldExport *entry=inbox->exports;entry;entry=entry->next) {
            if(cost && *cost<UINTPTR_MAX) ++*cost;
            if(entry->name==exposed) { registered=entry->registered>0; break; }
        }
    inbox_unlock(inbox); return registered;
}
void beam_world_note_registered(BeamWorld *world,Eterm name,int delta)
{
    if(!world || !world->inbox) return;
    BeamWorldInbox *inbox=world->inbox;
    inbox_lock(inbox);
    for(BeamWorldExport *entry=inbox->exports;entry;entry=entry->next)
        if(entry->name==name) {
            if(delta<0 && !entry->registered) abort();
            entry->registered+=delta; break;
        }
    inbox_unlock(inbox);
}
/* World lock held. Each message goes to whoever is registered under its name
 * now; with nobody there it is dropped, as a send to a dead process would be. */
static void deliver_all(BeamWorld *world,BeamInboxMessage *messages)
{
    for(BeamInboxMessage *message=messages;message;message=message->next)
        beam_message_deliver_bound(world,message->exposed,message->bytes,message->size);
    free_messages(world->inbox,messages);
}
static BeamInboxMessage *take_messages(BeamWorldInbox *inbox)
{
    BeamInboxMessage *messages=inbox->head;
    inbox->head=inbox->tail=NULL; inbox->bytes=0; return messages;
}
void beam_world_drain_inbox(BeamWorld *world)
{
    if(!world->inbox) return;
    /* Double-buffered, as workerd's deferred queues: swap the list out under
     * the inbox mutex, decode it under the world lock alone. */
    inbox_lock(world->inbox);
    BeamInboxMessage *messages=take_messages(world->inbox);
    inbox_unlock(world->inbox);
    deliver_all(world,messages);
}
int beam_world_inbox_pending(BeamWorld *world)
{
    if(!world->inbox) return 0;
    inbox_lock(world->inbox);
    int pending=world->inbox->head!=NULL;
    inbox_unlock(world->inbox); return pending;
}
/* Called by a sender holding its own world lock. If the target is idle the
 * sender takes its lock without waiting and delivers at once, so the message
 * is in the receiver's memory when the send returns, as it always was;
 * otherwise the target is woken and decodes it when it next runs. trylock
 * never waits, so holding two world locks here cannot deadlock. */
void beam_world_inbox_post(BeamWorldInbox *inbox,Eterm exposed,const unsigned char *bytes,size_t size)
{
    inbox_lock(inbox);
    BeamWorld *target=inbox->world; void *memory;
    if(!target || size>BEAM_CALL_QUEUE_LIMIT-inbox->bytes ||
       beam_alloc_domain_allocate(&inbox->messages,sizeof(BeamInboxMessage)+size,&memory)!=BEAM_ALLOC_OK) {
        inbox_unlock(inbox); return;
    }
    BeamInboxMessage *message=memory;
    message->next=NULL; message->exposed=exposed; message->size=size;
    if(size) memcpy(message->bytes,bytes,size);
    if(inbox->tail) inbox->tail->next=message; else inbox->head=message;
    inbox->tail=message; inbox->bytes+=size;
    BeamEngine *engine=target->engine;
    int held=engine->serial || beam_mutex_trylock(&target->mutex);
    if(!held) { beam_world_schedule(target); inbox_unlock(inbox); return; }
    BeamInboxMessage *messages=take_messages(inbox);
    inbox_unlock(inbox);
    deliver_all(target,messages);
    beam_world_schedule(target); /* its receiver is runnable now */
    if(!engine->serial) beam_mutex_unlock(&target->mutex);
}
/* Drops a reference under the world lock. The last one marks the world dead;
 * world_leave unlinks and frees it once the lock is released. Only host
 * control drops the last reference: a worker's call completion never does,
 * because the world's host owner or the call's own handle is still live. */
static void world_unref(BeamWorld *world)
{
    if(!world->references) abort();
    if(--world->references) return;
    if(!beam_world_host_borrowed(world) || world->owner_live || world->phase!=BEAM_WORLD_RECLAIMED || world->calls ||
       world->outstanding || world->queued_bytes || world->budgets || world->tasks) abort();
    world->dead=1;
}
void beam_world_destroy_locked(BeamWorld *world)
{
    BeamEngine *engine=world->engine;
    if(!world->unlinked || (__atomic_load_n(&world->sched,__ATOMIC_ACQUIRE)&(BEAM_SCHED_QUEUED|BEAM_SCHED_RUNNING))) abort();
    /* Bindings hold their target's inbox, not the target, so cycles cannot
     * keep worlds alive and a sender can always tell a target has gone. */
    while(world->bindings) {
        BeamWorldBinding *next=world->bindings->next;
        inbox_release_locked(engine,world->bindings->target);
        beam_release(engine->domain,world->bindings); world->bindings=next;
    }
    if(world->inbox) inbox_release_locked(engine,world->inbox); /* closing lets go of it first */
    if(beam_alloc_domain_destroy(&world->domain)!=BEAM_ALLOC_OK) abort();
    beam_cond_destroy(&world->settled);
    beam_mutex_destroy(&world->mutex);
    beam_release(engine->domain,world);
}
static BeamWorldStatus memory_status(BeamWorld *world,BeamWorldStatus status)
{
    return status==BEAM_WORLD_NO_MEMORY && beam_alloc_domain_failure(&world->domain)==BEAM_ALLOC_LIMIT?
        BEAM_WORLD_MEMORY_LIMIT:status;
}
BeamWorldStatus beam_world_create_with_overrides(BeamEngine *engine,const BeamResourceOverrides *overrides,BeamWorld **out)
{
    BeamWorld *world; void *memory; BeamCodeStatus status;
    if(!out) return BEAM_WORLD_INVALID;
    *out=NULL; if(!engine) return BEAM_WORLD_INVALID;
    if(!beam_engine_is_open(engine)) return BEAM_WORLD_CLOSED;
    BeamResourceLimits limits=engine->limits;
    if(overrides) {
        if((overrides->has_memory!=0 && overrides->has_memory!=1) ||
           (overrides->has_work!=0 && overrides->has_work!=1) ||
           (overrides->has_virtual_time!=0 && overrides->has_virtual_time!=1) ||
           (overrides->virtual_auto_advance!=0 && overrides->virtual_auto_advance!=1) ||
           (overrides->virtual_auto_advance && !overrides->has_virtual_time) ||
           (overrides->has_virtual_time && overrides->virtual_epoch_ms>UINT64_MAX/UINT64_C(1000000)))
            return BEAM_WORLD_INVALID;
        if(overrides->has_memory) limits.memory_bytes=overrides->memory_bytes;
        if(overrides->has_work) limits.invocation_work=overrides->invocation_work;
    }
    if(!beam_resource_limits_valid(limits)) return BEAM_WORLD_INVALID;
    /* A serial Engine runs one thing at a time, including world creation. */
    BeamEngineLock serial=engine->serial?beam_engine_lock(engine):(BeamEngineLock){NULL,0};
    BeamEngineLock lock=beam_engine_lock(engine);
    if(beam_alloc_domain_allocate(engine->domain,sizeof(*world),&memory)!=BEAM_ALLOC_OK) {
        beam_engine_unlock(engine,lock); beam_engine_unlock(engine,serial); return BEAM_WORLD_NO_MEMORY;
    }
    /* Its place in the deadline heap, so scheduling it never allocates. */
    if(!beam_engine_reserve_world_locked(engine)) {
        beam_release(engine->domain,memory);
        beam_engine_unlock(engine,lock); beam_engine_unlock(engine,serial); return BEAM_WORLD_NO_MEMORY;
    }
    world=memory; memset(world,0,sizeof(*world)); world->engine=engine; world->limits=limits;
    if(overrides && overrides->has_virtual_time) {
        world->virtual_time=1;
        world->virtual_auto_advance=overrides->virtual_auto_advance;
        world->virtual_epoch_ns=overrides->virtual_epoch_ms*UINT64_C(1000000);
    }
    if(beam_alloc_scope_init(engine->domain,&world->domain,limits.memory_bytes)!=BEAM_ALLOC_OK) {
        beam_engine_unreserve_world_locked(engine);
        beam_release(engine->domain,world); beam_engine_unlock(engine,lock); beam_engine_unlock(engine,serial);
        return BEAM_WORLD_RESOURCE_LIMIT;
    }
    beam_engine_unlock(engine,lock);
    int mutex_ready=!beam_mutex_init(&world->mutex);
    if(mutex_ready && beam_cond_init(&world->settled)) {
        beam_mutex_destroy(&world->mutex);
        mutex_ready=0;
    }
    if(!mutex_ready) {
        lock=beam_engine_lock(engine);
        beam_engine_unreserve_world_locked(engine);
        if(beam_alloc_domain_destroy(&world->domain)!=BEAM_ALLOC_OK) abort();
        beam_release(engine->domain,world); beam_engine_unlock(engine,lock); beam_engine_unlock(engine,serial);
        return BEAM_WORLD_NO_MEMORY;
    }
    /* Not yet published: no other thread can reach the world while it loads. */
    world->inbox=inbox_create(engine,world);
    status=world->inbox?beam_code_space_create_in_domain(engine,&world->domain,&world->space):BEAM_CODE_NO_MEMORY;
    if(status==BEAM_CODE_OK) status=beam_code_preload(world->space);
    if(status!=BEAM_CODE_OK) {
        BeamWorldStatus result=memory_status(world,code_status(status));
        if(world->space && beam_code_space_destroy(world->space)!=BEAM_CODE_OK) abort();
        lock=beam_engine_lock(engine);
        beam_engine_unreserve_world_locked(engine);
        if(world->inbox) inbox_release_locked(engine,world->inbox);
        if(beam_alloc_domain_destroy(&world->domain)!=BEAM_ALLOC_OK) abort();
        beam_cond_destroy(&world->settled);
        beam_mutex_destroy(&world->mutex);
        beam_release(engine->domain,world); beam_engine_unlock(engine,lock); beam_engine_unlock(engine,serial);
        return result;
    }
    world->references=1; world->owner_live=1; world->phase=BEAM_WORLD_LOADING;
    lock=beam_engine_lock(engine);
    world->next=engine->worlds; engine->worlds=world; *out=world;
    beam_engine_unlock(engine,lock); beam_engine_unlock(engine,serial); return BEAM_WORLD_OK;
}
BeamWorldStatus beam_world_create(BeamEngine *engine,BeamWorld **out)
{ return beam_world_create_with_overrides(engine,NULL,out); }
BeamWorldStatus beam_world_advance_time(BeamWorld *world,uint64_t milliseconds)
{
    if(!world || milliseconds>UINT64_MAX/UINT64_C(1000000)) return BEAM_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    BeamWorldStatus status=BEAM_WORLD_OK;
    uint64_t delta=milliseconds*UINT64_C(1000000);
    if(closed(world)) status=BEAM_WORLD_CLOSED;
    else if(!world->virtual_time) status=BEAM_WORLD_INVALID_STATE;
    else if(delta>UINT64_MAX-world->virtual_monotonic_ns ||
            world->virtual_epoch_ns>UINT64_MAX-world->virtual_monotonic_ns-delta)
        status=BEAM_WORLD_LIMIT;
    else {
        world->virtual_monotonic_ns+=delta;
        beam_world_schedule(world);
    }
    world_leave(world,guard);
    return status;
}
BeamWorldStatus beam_world_resource_usage(BeamWorld *world,BeamWorldResourceUsage *out)
{
    if(!out || !world) return BEAM_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    BeamAllocUsage usage=beam_alloc_domain_usage(&world->domain);
    *out=(BeamWorldResourceUsage){world->limits,usage.current,usage.peak,closed(world)};
    world_leave(world,guard); return BEAM_WORLD_OK;
}
BeamWorldStatus beam_world_load_batch_report(BeamWorld *world,const BeamBytesView *modules,size_t count,
                                               BeamWorldLoadReport *report)
{
    return beam_world_load_batch_report_with_policy(world,modules,count,BEAM_WORLD_ON_LOAD_REJECT,report);
}
BeamWorldStatus beam_world_load_batch_report_with_policy(BeamWorld *world,const BeamBytesView *modules,size_t count,
                                               BeamWorldOnLoadPolicy policy,BeamWorldLoadReport *report)
{
    BeamWorldStatus status; BeamCodeInput single,*inputs=NULL; void *memory=NULL; size_t i,bytes;
    BeamBeamError error;
    if(report) *report=(BeamWorldLoadReport){.stage="arguments"};
    if(!world || !modules || !count ||
       (policy!=BEAM_WORLD_ON_LOAD_REJECT && policy!=BEAM_WORLD_ON_LOAD_DEFER_DENIED_NIF)) return BEAM_WORLD_INVALID;
    if(count>BEAM_CODE_BATCH_MODULE_LIMIT) return BEAM_WORLD_LIMIT;
    for(i=0;i<count;++i) if(!modules[i].data || !modules[i].size) return BEAM_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    if(closed(world)) status=BEAM_WORLD_CLOSED;
    else if(world->phase!=BEAM_WORLD_LOADING) status=BEAM_WORLD_INVALID_STATE;
    else {
        beam_alloc_domain_begin_operation(&world->domain);
        if(count==1) {
            single=(BeamCodeInput){modules[0].data,modules[0].size};
            inputs=&single;
        } else if(!beam_size_mul(count,sizeof(*inputs),&bytes) ||
                  beam_alloc_domain_allocate(&world->domain,bytes,&memory)!=BEAM_ALLOC_OK) {
            status=memory_status(world,BEAM_WORLD_NO_MEMORY);
            if(report) report->stage="batch input descriptors";
            goto done;
        } else {
            inputs=memory;
            for(i=0;i<count;++i) inputs[i]=(BeamCodeInput){modules[i].data,modules[i].size};
        }
        BeamCodeOnLoadPolicy code_policy=policy==BEAM_WORLD_ON_LOAD_DEFER_DENIED_NIF?
            BEAM_CODE_ON_LOAD_DEFER_DENIED_NIF:BEAM_CODE_ON_LOAD_REJECT;
        status=memory_status(world,code_status(beam_code_load_batch_with_policy(
            world->space,inputs,count,code_policy,&error,report)));
        if(memory && beam_alloc_domain_release(&world->domain,memory)!=BEAM_ALLOC_OK) abort();
    }
done:
    world_leave(world,guard); return status;
}
BeamWorldStatus beam_world_load_report(BeamWorld *world,BeamBytesView bytes,BeamWorldLoadReport *report)
{
    return beam_world_load_batch_report(world,&bytes,1,report);
}
BeamWorldStatus beam_world_load(BeamWorld *world,BeamBytesView bytes)
{
    return beam_world_load_report(world,bytes,NULL);
}
static BeamWorldStatus atom_status(BeamAtomStatus status)
{
    switch(status) {
    case BEAM_ATOM_OK: return BEAM_WORLD_OK;
    case BEAM_ATOM_NO_MEMORY: return BEAM_WORLD_NO_MEMORY;
    case BEAM_ATOM_LIMIT: return BEAM_WORLD_LIMIT;
    case BEAM_ATOM_NOT_FOUND: return BEAM_WORLD_NOT_FOUND;
    default: return BEAM_WORLD_INVALID;
    }
}
static int exposes(const BeamWorld *world,Eterm name)
{
    if(!world->inbox) return 0; /* stopped */
    for(const BeamWorldExport *entry=world->inbox->exports;entry;entry=entry->next) if(entry->name==name) return 1;
    return 0;
}
const BeamWorldBinding *beam_world_binding_find(const BeamWorld *world,Eterm local,Uint *cost)
{
    for(const BeamWorldBinding *binding=world?world->bindings:NULL;binding;binding=binding->next) {
        if(cost && *cost<UINTPTR_MAX) ++*cost;
        if(binding->local==local) return binding;
    }
    return NULL;
}
BeamWorldStatus beam_world_expose(BeamWorld *world,BeamBytesView name)
{
    if(!world || !name.data || !name.size) return BEAM_WORLD_INVALID;
    BeamEngine *engine=world->engine; BeamWorldStatus status; Eterm atom; void *memory;
    WorldGuard guard=world_enter(world);
    if(closed(world)) status=BEAM_WORLD_CLOSED;
    else if(world->phase!=BEAM_WORLD_LOADING) status=BEAM_WORLD_INVALID_STATE;
    else if((status=atom_status(beam_atoms_intern(world->space->atoms,name.data,name.size,&atom)))!=BEAM_WORLD_OK) {}
    else if(atom==am_undefined) status=BEAM_WORLD_INVALID;
    else if(exposes(world,atom)) status=BEAM_WORLD_INVALID_STATE;
    else if(!engine_allocate(engine,sizeof(BeamWorldExport),&memory)) status=BEAM_WORLD_NO_MEMORY;
    else {
        BeamWorldExport *entry=memory; entry->name=atom; entry->registered=0;
        inbox_lock(world->inbox);
        entry->next=world->inbox->exports; world->inbox->exports=entry;
        inbox_unlock(world->inbox); status=BEAM_WORLD_OK;
    }
    world_leave(world,guard); return status;
}
BeamWorldStatus beam_world_add_natives(BeamWorld *world,const BeamNativeLibrarySpec *spec)
{
    if(!world || !spec) return BEAM_WORLD_INVALID;
    BeamWorldStatus status;
    WorldGuard guard=world_enter(world);
    if(closed(world)) status=BEAM_WORLD_CLOSED;
    else if(world->phase!=BEAM_WORLD_LOADING) status=BEAM_WORLD_INVALID_STATE;
    else switch(beam_code_add_natives(world->space,spec)) {
    case BEAM_NATIVE_OK: status=BEAM_WORLD_OK; break;
    case BEAM_NATIVE_EXISTS: status=BEAM_WORLD_INVALID_STATE; break;
    case BEAM_NATIVE_NO_MEMORY: status=BEAM_WORLD_NO_MEMORY; break;
    case BEAM_NATIVE_LIMIT: status=BEAM_WORLD_LIMIT; break;
    default: status=BEAM_WORLD_INVALID; break;
    }
    world_leave(world,guard); return status;
}
BeamWorldStatus beam_world_bind(BeamWorld *world,BeamBytesView local,BeamWorld *target,BeamBytesView exposed)
{
    if(!world || !target || world==target || !local.data || !local.size || !exposed.data || !exposed.size)
        return BEAM_WORLD_INVALID;
    /* An inbox is scheduled by its own Engine's workers. */
    if(world->engine!=target->engine) return BEAM_WORLD_INVALID;
    BeamEngine *engine=world->engine; BeamWorldStatus status; Eterm name,atom; void *memory;
    /* Host control holds both locks, in address order; workers never hold two
     * world locks while waiting, so this cannot deadlock with them. */
    BeamWorld *first=world<target?world:target,*second=world<target?target:world;
    WorldGuard first_guard=world_enter(first),second_guard=world_enter(second);
    if(closed(world) || closed(target)) status=BEAM_WORLD_CLOSED;
    else if(world->phase!=BEAM_WORLD_LOADING) status=BEAM_WORLD_INVALID_STATE;
    else if(beam_atoms_find(target->space->atoms,exposed.data,exposed.size,&name)!=BEAM_ATOM_OK ||
            !exposes(target,name)) status=BEAM_WORLD_NOT_FOUND;
    else if((status=atom_status(beam_atoms_intern(world->space->atoms,local.data,local.size,&atom)))!=BEAM_WORLD_OK) {}
    else if(atom==am_undefined) status=BEAM_WORLD_INVALID;
    else if(beam_world_binding_find(world,atom,NULL)) status=BEAM_WORLD_INVALID_STATE;
    else {
        BeamEngineLock lock=beam_engine_lock(engine);
        if(beam_alloc_domain_allocate(engine->domain,sizeof(BeamWorldBinding),&memory)!=BEAM_ALLOC_OK) status=BEAM_WORLD_NO_MEMORY;
        else {
            BeamWorldBinding *binding=memory;
            *binding=(BeamWorldBinding){world->bindings,atom,name,target->inbox};
            ++target->inbox->references; world->bindings=binding; status=BEAM_WORLD_OK;
        }
        beam_engine_unlock(engine,lock);
    }
    world_leave(second,second_guard); world_leave(first,first_guard); return status;
}
static BeamWorldStatus resolve(BeamWorld *world,BeamBytesView module,BeamBytesView function,BeamCodeEntry **entry)
{
    Eterm m,f; BeamAtomStatus status;
    status=beam_atoms_find(world->space->atoms,module.data,module.size,&m);
    if(status==BEAM_ATOM_OK) status=beam_atoms_find(world->space->atoms,function.data,function.size,&f);
    if(status!=BEAM_ATOM_OK) return status==BEAM_ATOM_NOT_FOUND?BEAM_WORLD_NOT_FOUND:BEAM_WORLD_INVALID;
    return code_status(beam_code_entry_acquire(world->space,m,f,1,entry));
}
static BeamWorldStatus admit_locked(BeamWorld *world,BeamBytesView module,BeamBytesView function,
                           BeamBytesView input,int starting,BeamCall **out)
{
    BeamCall *call; BeamCodeEntry *entry=NULL; void *memory;
    BeamWorldStatus status; BeamEngineStatus task_status; size_t charge;
    if(!out) return BEAM_WORLD_INVALID;
    *out=NULL;
    if(!world) return BEAM_WORLD_INVALID;
    if(!beam_world_host_borrowed(world)) abort();
    if(closed(world)) { status=BEAM_WORLD_CLOSED; goto done; }
    if((module.size && !module.data) || (function.size && !function.data) ||
       (input.size && !input.data) || module.size>1020 || function.size>1020) {
        status=BEAM_WORLD_INVALID; goto done;
    }
    if(input.size>BEAM_CALL_BYTES_LIMIT) { status=BEAM_WORLD_LIMIT; goto done; }
    charge=input.size+BEAM_CALL_BYTES_LIMIT; /* reserve worst-case output before accepting */
    if(world->phase!=(starting?BEAM_WORLD_LOADING:BEAM_WORLD_RUNNING)) { status=BEAM_WORLD_INVALID_STATE; goto done; }
    if(world->references==SIZE_MAX) { status=BEAM_WORLD_LIMIT; goto done; }
    if(world->outstanding==BEAM_CALL_COUNT_LIMIT || charge>BEAM_CALL_QUEUE_LIMIT-world->queued_bytes) {
        status=BEAM_WORLD_FULL; goto done;
    }
    beam_alloc_domain_begin_operation(&world->domain);
    status=resolve(world,module,function,&entry); if(status!=BEAM_WORLD_OK) goto done;
    if(!engine_allocate(world->engine,sizeof(*call),&memory)) {
        status=BEAM_WORLD_NO_MEMORY; goto release_entry;
    }
    call=memory; memset(call,0,sizeof(*call)); call->world=world;
    call->status=BEAM_WORLD_PENDING; call->owner_live=1; call->slot_held=1; call->charge=charge;
    call->budget=beam_work_budget_create(world);
    if(!call->budget) {
        engine_release(world->engine,call); status=memory_status(world,BEAM_WORLD_NO_MEMORY); goto release_entry;
    }
    beam_work_domain_borrow(&world->domain,call->budget);
    task_status=beam_task_create_call_locked(world->engine,entry,input,call,&call->task);
    beam_work_domain_borrow(&world->domain,NULL);
    beam_work_domain_clear_failure(&world->domain);
    if(task_status!=BEAM_ENGINE_OK) {
        beam_work_budget_release(call->budget);
        engine_release(world->engine,call);
        status=beam_alloc_domain_failure(&world->domain)==BEAM_ALLOC_WORK_LIMIT?BEAM_WORLD_WORK_LIMIT:
            memory_status(world,task_status==BEAM_ENGINE_NO_MEMORY?BEAM_WORLD_NO_MEMORY:BEAM_WORLD_INVALID); goto release_entry;
    }
    /* Worker publication is protected by the world lock. No fallible work
     * follows; failed start never leaves a half-started world or lost status. */
    call->budget->call=call;
    call->next=world->calls; world->calls=call; ++world->references;
    ++world->outstanding; world->queued_bytes+=charge;
    if(starting) world->phase=BEAM_WORLD_RUNNING;
    *out=call; status=BEAM_WORLD_OK;
release_entry:
    beam_code_entry_release(entry);
done:
    return status;
}
static BeamWorldStatus admit(BeamWorld *world,BeamBytesView module,BeamBytesView function,
                           BeamBytesView input,int starting,BeamCall **out)
{
    if(!out) return BEAM_WORLD_INVALID;
    *out=NULL; if(!world) return BEAM_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    BeamWorldStatus status=admit_locked(world,module,function,input,starting,out);
    world_leave(world,guard); return status;
}
BeamWorldStatus beam_world_start_locked(BeamWorld *w,BeamBytesView m,BeamBytesView f,BeamBytesView b,BeamCall **out)
{ return admit_locked(w,m,f,b,1,out); }
BeamWorldStatus beam_world_start(BeamWorld *w,BeamBytesView m,BeamBytesView f,BeamBytesView b,BeamCall **out)
{ return admit(w,m,f,b,1,out); }
BeamWorldStatus beam_world_call(BeamWorld *w,BeamBytesView m,BeamBytesView f,BeamBytesView b,BeamCall **out)
{ return admit(w,m,f,b,0,out); }

static BeamWorldStatus copy_result(BeamCall *call,BeamProcess *process)
{
    BeamBitstringView view; size_t size,source_bits; void *memory;
    if(!beam_bitstring_view(beam_process_result(process),&view) || view.bit_size%8) return BEAM_WORLD_BAD_RESULT;
    size=view.bit_size/8; if(size>BEAM_CALL_BYTES_LIMIT) return BEAM_WORLD_LIMIT;
    if(!size) return BEAM_WORLD_OK;
    if(!beam_work_domain_charge(&call->world->domain,beam_work_bulk_units(size))) return BEAM_WORLD_WORK_LIMIT;
    if(beam_alloc_domain_allocate(&call->world->domain,size,&memory)!=BEAM_ALLOC_OK)
        return beam_alloc_domain_failure(&call->world->domain)==BEAM_ALLOC_WORK_LIMIT?BEAM_WORLD_WORK_LIMIT:
            memory_status(call->world,BEAM_WORLD_NO_MEMORY);
    call->bytes=memory; call->size=size;
    /* Valid owned views fit their backing binary. Treat broken internal
     * metadata as an invariant violation, not a successful truncated reply. */
    if(!beam_size_add(view.bit_offset,view.bit_size,&source_bits) || source_bits>SIZE_MAX-7 ||
       !beam_bits_copy(view.data,(source_bits+7)/8,view.bit_offset,
                     call->bytes,size,0,view.bit_size)) abort();
    return BEAM_WORLD_OK;
}
void beam_call_complete(BeamCall *call,BeamProcess *process,BeamTaskStatus status)
{
    BeamWorld *world=call->world;
    if(call->status!=BEAM_WORLD_PENDING || world->queued_bytes<call->charge) abort();
    world->queued_bytes-=call->charge; call->charge=0;
    switch(status) {
    case BEAM_TASK_DONE: call->status=call->owner_live?copy_result(call,process):BEAM_WORLD_OK; break;
    case BEAM_TASK_EXCEPTION: call->status=BEAM_WORLD_EXCEPTION; break;
    case BEAM_TASK_NO_MEMORY: call->status=BEAM_WORLD_NO_MEMORY; break;
    case BEAM_TASK_MEMORY_LIMIT: call->status=BEAM_WORLD_MEMORY_LIMIT; break;
    case BEAM_TASK_WORK_LIMIT: call->status=BEAM_WORLD_WORK_LIMIT; break;
    case BEAM_TASK_LIMIT: call->status=BEAM_WORLD_RESOURCE_LIMIT; break;
    case BEAM_TASK_CAPABILITY_DENIED:
        assert(call->budget && call->budget->capability_failure);
        call->capability_failure=call->budget->capability_failure;
        call->status=BEAM_WORLD_CAPABILITY_DENIED; break;
    case BEAM_TASK_REFUSED: call->status=BEAM_WORLD_EXECUTION_REFUSED; break;
    case BEAM_TASK_ENVIRONMENT: call->status=BEAM_WORLD_ENVIRONMENT; break;
    case BEAM_TASK_CANCELLED: call->status=BEAM_WORLD_CANCELLED; break;
    default: abort();
    }
    if((call->status==BEAM_WORLD_WORK_LIMIT && world->domain.failed_work && call->budget!=world->domain.failed_work) ||
       (call->status==BEAM_WORLD_MEMORY_LIMIT && world->domain.work && call->budget!=world->domain.work))
        call->status=BEAM_WORLD_CANCELLED; // Failure belongs to the causally selected sender, not this other root.
    if(call->budget) call->budget->call=NULL; // No later background failure rewrites a terminal reply.
    call->charge=call->size;
    if(call->charge>BEAM_CALL_QUEUE_LIMIT-world->queued_bytes) abort();
    world->queued_bytes+=call->charge;
    settle(world);
}
static void release_payload(BeamCall *call)
{
    BeamWorld *world=call->world;
    beam_release(&world->domain,call->bytes); call->bytes=NULL; call->size=0;
    if(call->charge>world->queued_bytes) abort();
    world->queued_bytes-=call->charge; call->charge=0;
    if(call->slot_held) {
        if(!world->outstanding) abort(); --world->outstanding; call->slot_held=0;
    }
    beam_work_budget_release(call->budget); call->budget=NULL;
}
void beam_call_discard_completed(BeamCall *call)
{
    BeamWorld *world=call->world; BeamCall **link;
    if(call->owner_live || call->status==BEAM_WORLD_PENDING || call->task) abort();
    for(link=&world->calls;*link && *link!=call;link=&(*link)->next) {}
    if(!*link) abort(); *link=call->next;
    release_payload(call); engine_release(world->engine,call); world_unref(world);
}
BeamWorldStatus beam_call_poll(BeamCall *call,BeamBytesView *out)
{
    BeamWorldStatus status;
    if(!out) return BEAM_WORLD_INVALID;
    *out=(BeamBytesView){NULL,0}; if(!call) return BEAM_WORLD_INVALID;
    BeamWorld *world=call->world; WorldGuard guard=world_enter(world);
    status=call->consumed?BEAM_WORLD_CLOSED:call->status;
    if(status==BEAM_WORLD_OK) *out=(BeamBytesView){call->bytes,call->size};
    world_leave(world,guard); return status;
}
static int call_settled(const void *subject)
{ const BeamCall *call=subject; return call->consumed || call->status!=BEAM_WORLD_PENDING; }
BeamWorldStatus beam_call_wait(BeamCall *call,uint64_t timeout_ns,BeamBytesView *out)
{
    BeamWorldStatus status;
    if(!out) return BEAM_WORLD_INVALID;
    *out=(BeamBytesView){NULL,0}; if(!call) return BEAM_WORLD_INVALID;
    uint64_t deadline=beam_deadline_after(timeout_ns);
    BeamWorld *world=call->world; WorldGuard guard=world_enter(world);
    if(timeout_ns) world_sleep_until(world,guard,call_settled,call,deadline);
    status=call->consumed?BEAM_WORLD_CLOSED:call->status;
    if(status==BEAM_WORLD_OK) *out=(BeamBytesView){call->bytes,call->size};
    world_leave(world,guard); return status;
}
const BeamCapabilityFailure *beam_call_capability_failure(BeamCall *call)
{
    if(!call) return NULL;
    BeamWorld *world=call->world; WorldGuard guard=world_enter(world);
    const BeamCapabilityFailure *failure=(!call->consumed && call->status==BEAM_WORLD_CAPABILITY_DENIED)
        ?call->capability_failure:NULL;
    world_leave(world,guard);
    return failure;
}
BeamWorldStatus beam_call_consume(BeamCall *call)
{
    BeamWorldStatus status;
    if(!call) return BEAM_WORLD_INVALID;
    BeamWorld *world=call->world; WorldGuard guard=world_enter(world);
    if(call->consumed) status=BEAM_WORLD_CLOSED;
    else if(call->status==BEAM_WORLD_PENDING) status=BEAM_WORLD_PENDING;
    else {
        release_payload(call); call->consumed=1;
        beam_task_release_locked(call->task); call->task=NULL; status=BEAM_WORLD_OK;
    }
    world_leave(world,guard); return status;
}
BeamWorldStatus beam_call_cancel_locked(BeamCall *call)
{
    if(!call) return BEAM_WORLD_INVALID;
    if(!beam_world_host_borrowed(call->world)) abort();
    BeamWorldStatus status=call->consumed?BEAM_WORLD_CLOSED:
        (call->status==BEAM_WORLD_PENDING?BEAM_WORLD_OK:BEAM_WORLD_INVALID_STATE);
    if(status==BEAM_WORLD_OK) beam_task_cancel_family_locked(call->budget,BEAM_TASK_CANCELLED);
    return status;
}
BeamWorldStatus beam_call_cancel(BeamCall *call)
{
    if(!call) return BEAM_WORLD_INVALID;
    BeamWorld *world=call->world; WorldGuard guard=world_enter(world);
    BeamWorldStatus status=beam_call_cancel_locked(call);
    world_leave(world,guard); return status;
}
void beam_call_release(BeamCall *call)
{
    if(!call) return;
    BeamWorld *world=call->world; WorldGuard guard=world_enter(world);
    if(!call->owner_live) abort(); call->owner_live=0;
    if(call->status!=BEAM_WORLD_PENDING) {
        beam_task_release_locked(call->task); call->task=NULL; beam_call_discard_completed(call);
    } /* A dropped pending handle does not cancel accepted guest work. */
    world_leave(world,guard);
}

static void retire_one(BeamWorld *world)
{
    if(world->space->modules) {
        /* A single eagerly-published batch may contain mutual import cycles;
         * retire its closed namespace as one group after every user has drained. */
        if(beam_code_unload_all(world->space)!=BEAM_CODE_OK) abort();
        return;
    }
    if(beam_code_space_destroy(world->space)!=BEAM_CODE_OK) abort();
    world->space=NULL; world->phase=BEAM_WORLD_RECLAIMED;
    settle(world);
}
void beam_world_retire_step(BeamWorld *world)
{
    if(world->phase==BEAM_WORLD_STOPPING) retire_one(world);
}
static void close_admission(BeamWorld *world)
{
    BeamCall *call,*next;
    world->phase=BEAM_WORLD_STOPPING;
    inbox_close(world);
    beam_timer_cancel_world(world);
    for(call=world->calls;call;call=next) {
        next=call->next;
        if(call->status==BEAM_WORLD_PENDING) beam_task_cancel_locked(call->task);
    }
    beam_task_cancel_world_children_locked(world);
    if(!world->engine->worker_started)
        while(world->phase!=BEAM_WORLD_RECLAIMED) retire_one(world);
    else beam_world_schedule(world); /* a worker retires it */
}
void beam_world_close_for_limit_locked(BeamWorld *world)
{ if(!closed(world)) close_admission(world); }
BeamWorldStatus beam_world_stop_locked(BeamWorld *world,BeamReclamation **out)
{
    BeamReclamation *reclamation; void *memory; BeamWorldStatus status;
    if(!out) return BEAM_WORLD_INVALID;
    *out=NULL; if(!world) return BEAM_WORLD_INVALID;
    if(!beam_world_host_borrowed(world)) abort();
    if(closed(world)) status=BEAM_WORLD_CLOSED;
    else if(world->references==SIZE_MAX) status=BEAM_WORLD_LIMIT;
    else if(!engine_allocate(world->engine,sizeof(*reclamation),&memory))
        status=BEAM_WORLD_NO_MEMORY;
    else {
        reclamation=memory; reclamation->world=world; reclamation->consumed=0; ++world->references;
        close_admission(world); *out=reclamation; status=BEAM_WORLD_OK;
    }
    return status;
}
BeamWorldStatus beam_world_stop(BeamWorld *world,BeamReclamation **out)
{
    if(!out) return BEAM_WORLD_INVALID;
    *out=NULL; if(!world) return BEAM_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    BeamWorldStatus status=beam_world_stop_locked(world,out);
    world_leave(world,guard); return status;
}
void beam_world_release(BeamWorld *world)
{
    if(!world) return;
    WorldGuard guard=world_enter(world);
    if(!world->owner_live) abort();
    if(!closed(world)) close_admission(world);
    /* Destruction cannot strand an orphan world waiting for another host wait.
     * All guest processes are at a safepoint; this is cleanup, not host execution. */
    while(world->phase!=BEAM_WORLD_RECLAIMED) retire_one(world);
    world->owner_live=0; world_unref(world); world_leave(world,guard);
}
BeamWorldStatus beam_reclamation_poll(BeamReclamation *reclamation)
{
    BeamWorldStatus status;
    if(!reclamation) return BEAM_WORLD_INVALID;
    BeamWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    status=reclamation->consumed?BEAM_WORLD_CLOSED:
        (world->phase==BEAM_WORLD_RECLAIMED?BEAM_WORLD_OK:BEAM_WORLD_PENDING);
    world_leave(world,guard); return status;
}
static int world_reclaimed(const void *subject)
{ const BeamReclamation *reclamation=subject; return reclamation->consumed || reclamation->world->phase==BEAM_WORLD_RECLAIMED; }
BeamWorldStatus beam_reclamation_wait(BeamReclamation *reclamation,uint64_t timeout_ns)
{
    BeamWorldStatus status;
    if(!reclamation) return BEAM_WORLD_INVALID;
    uint64_t deadline=beam_deadline_after(timeout_ns);
    BeamWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    if(timeout_ns) world_sleep_until(world,guard,world_reclaimed,reclamation,deadline);
    status=reclamation->consumed?BEAM_WORLD_CLOSED:
        (world->phase==BEAM_WORLD_RECLAIMED?BEAM_WORLD_OK:BEAM_WORLD_PENDING);
    world_leave(world,guard); return status;
}
BeamWorldStatus beam_reclamation_consume(BeamReclamation *reclamation)
{
    BeamWorldStatus status;
    if(!reclamation) return BEAM_WORLD_INVALID;
    BeamWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    status=reclamation->consumed?BEAM_WORLD_CLOSED:
        (world->phase==BEAM_WORLD_RECLAIMED?BEAM_WORLD_OK:BEAM_WORLD_PENDING);
    if(status==BEAM_WORLD_OK) reclamation->consumed=1;
    world_leave(world,guard); return status;
}
void beam_reclamation_release(BeamReclamation *reclamation)
{
    if(!reclamation) return;
    BeamWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    engine_release(world->engine,reclamation); world_unref(world); world_leave(world,guard);
}
