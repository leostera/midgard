/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * C-owned world/admission/completion state over the real loader and worker.
 */
#include "world_internal.h"
#include "timer.h"
#include "binary.h"
#include "bit_copy.h"
#include "work_budget_internal.h"
#include "message.h"

static LbWorldStatus code_status(LbCodeStatus status)
{
    switch(status) {
    case LB_CODE_OK: return LB_WORLD_OK;
    case LB_CODE_NO_MEMORY: return LB_WORLD_NO_MEMORY;
    case LB_CODE_FORMAT: return LB_WORLD_BAD_BEAM;
    case LB_CODE_LIMIT: return LB_WORLD_LIMIT;
    case LB_CODE_UNSUPPORTED: case LB_CODE_UNRESOLVED: return LB_WORLD_UNSUPPORTED;
    case LB_CODE_NOT_FOUND: return LB_WORLD_NOT_FOUND;
    case LB_CODE_CLOSED: return LB_WORLD_CLOSED;
    case LB_CODE_EXISTS: case LB_CODE_BUSY: return LB_WORLD_INVALID_STATE;
    default: return LB_WORLD_INVALID;
    }
}
static int closed(const LbWorld *world) { return world->phase>=LB_WORLD_STOPPING; }
static int engine_allocate(LbEngine *engine,size_t size,void **out)
{
    LbEngineLock lock=lb_engine_lock(engine);
    int ok=lb_alloc_domain_allocate(engine->domain,size,out)==LB_ALLOC_OK;
    lb_engine_unlock(engine,lock); return ok;
}
static void engine_release(LbEngine *engine,void *memory)
{
    LbEngineLock lock=lb_engine_lock(engine);
    lb_release(engine->domain,memory);
    lb_engine_unlock(engine,lock);
}
/* --- Host control. Every public operation on a world holds its lock: the
 * world mutex, or the Engine mutex when the Engine is serial. Inside a host
 * freeze (lb_engine_enter) nothing runs, so no lock is taken. */
typedef struct { LbEngineLock engine; int mutex, borrow; } WorldGuard;
static WorldGuard world_enter(LbWorld *world)
{
    LbEngine *engine=world->engine; WorldGuard guard={{NULL,0},0,world->control_borrow};
    if(engine->serial || lb_engine_held(engine)) guard.engine=lb_engine_lock(engine);
    else {
        /* Like V8's RequestInterrupt: a running worker ends its quantum early. */
        __atomic_add_fetch(&world->host_waiting,1,__ATOMIC_ACQ_REL);
        if(pthread_mutex_lock(&world->mutex)) abort();
        __atomic_sub_fetch(&world->host_waiting,1,__ATOMIC_ACQ_REL);
        guard.mutex=1;
    }
    world->control_borrow=1; return guard;
}
/* The world may be freed here, so callers never touch it afterwards. */
static void world_leave(LbWorld *world,WorldGuard guard)
{
    LbEngine *engine=world->engine;
    world->control_borrow=guard.borrow;
    if(!world->dead) {
        if(guard.mutex && pthread_mutex_unlock(&world->mutex)) abort();
        lb_engine_unlock(engine,guard.engine); return;
    }
    LbEngineLock lock=lb_engine_lock(engine);
    int destroy=lb_world_unlink_locked(world);
    if(guard.mutex && pthread_mutex_unlock(&world->mutex)) abort();
    if(destroy) lb_world_destroy_locked(world);
    int detached=!engine->control_borrow && lb_engine_is_detached(engine);
    lb_engine_unlock(engine,lock); lb_engine_unlock(engine,guard.engine);
    if(detached) lb_engine_release_detached(engine);
}
int lb_world_host_borrowed(const LbWorld *world)
{ return world->control_borrow || world->engine->control_borrow; }
/* --- Inboxes: how other worlds reach this one (see world_internal.h). */
static void free_messages(LbEngine *engine,LbInboxMessage *message)
{
    if(!message) return;
    LbEngineLock lock=lb_engine_lock(engine);
    while(message) { LbInboxMessage *next=message->next; lb_release(engine->domain,message); message=next; }
    lb_engine_unlock(engine,lock);
}
static LbWorldInbox *inbox_create(LbEngine *engine,LbWorld *world)
{
    void *memory;
    if(!engine_allocate(engine,sizeof(LbWorldInbox),&memory)) return NULL;
    LbWorldInbox *inbox=memory; memset(inbox,0,sizeof(*inbox));
    if(pthread_mutex_init(&inbox->mutex,NULL)) { engine_release(engine,inbox); return NULL; }
    inbox->world=world; inbox->references=1; return inbox;
}
/* Engine mutex held. */
static void inbox_release_locked(LbEngine *engine,LbWorldInbox *inbox)
{
    if(!inbox->references) abort();
    if(--inbox->references) return;
    while(inbox->head) { LbInboxMessage *next=inbox->head->next; lb_release(engine->domain,inbox->head); inbox->head=next; }
    while(inbox->exports) { LbWorldExport *next=inbox->exports->next; lb_release(engine->domain,inbox->exports); inbox->exports=next; }
    if(pthread_mutex_destroy(&inbox->mutex)) abort();
    lb_release(engine->domain,inbox);
}
static void inbox_lock(LbWorldInbox *inbox) { if(pthread_mutex_lock(&inbox->mutex)) abort(); }
static void inbox_unlock(LbWorldInbox *inbox) { if(pthread_mutex_unlock(&inbox->mutex)) abort(); }
/* Stopping refuses new messages and drops queued ones; senders now see an
 * unregistered name, and never touch this world again. The world lets go of
 * its inbox, so a stopped world keeps only its control record; bindings to it
 * keep the inbox until they go. */
static void inbox_close(LbWorld *world)
{
    LbWorldInbox *inbox=world->inbox;
    inbox_lock(inbox);
    LbInboxMessage *messages=inbox->head;
    inbox->world=NULL; inbox->head=inbox->tail=NULL; inbox->bytes=0;
    inbox_unlock(inbox);
    free_messages(world->engine,messages);
    LbEngineLock lock=lb_engine_lock(world->engine);
    inbox_release_locked(world->engine,inbox);
    lb_engine_unlock(world->engine,lock);
    world->inbox=NULL;
}
int lb_world_inbox_registered(LbWorldInbox *inbox,Eterm exposed,Uint *cost)
{
    int registered=0;
    inbox_lock(inbox);
    if(inbox->world)
        for(const LbWorldExport *entry=inbox->exports;entry;entry=entry->next) {
            if(cost && *cost<UINTPTR_MAX) ++*cost;
            if(entry->name==exposed) { registered=entry->registered>0; break; }
        }
    inbox_unlock(inbox); return registered;
}
void lb_world_note_registered(LbWorld *world,Eterm name,int delta)
{
    if(!world || !world->inbox) return;
    LbWorldInbox *inbox=world->inbox;
    inbox_lock(inbox);
    for(LbWorldExport *entry=inbox->exports;entry;entry=entry->next)
        if(entry->name==name) {
            if(delta<0 && !entry->registered) abort();
            entry->registered+=delta; break;
        }
    inbox_unlock(inbox);
}
/* World lock held. Each message goes to whoever is registered under its name
 * now; with nobody there it is dropped, as a send to a dead process would be. */
static void deliver_all(LbWorld *world,LbInboxMessage *messages)
{
    for(LbInboxMessage *message=messages;message;message=message->next)
        lb_message_deliver_bound(world,message->exposed,message->bytes,message->size);
    free_messages(world->engine,messages);
}
static LbInboxMessage *take_messages(LbWorldInbox *inbox)
{
    LbInboxMessage *messages=inbox->head;
    inbox->head=inbox->tail=NULL; inbox->bytes=0; return messages;
}
void lb_world_drain_inbox(LbWorld *world)
{
    if(!world->inbox) return;
    /* Double-buffered, as workerd's deferred queues: swap the list out under
     * the inbox mutex, decode it under the world lock alone. */
    inbox_lock(world->inbox);
    LbInboxMessage *messages=take_messages(world->inbox);
    inbox_unlock(world->inbox);
    deliver_all(world,messages);
}
int lb_world_inbox_pending(LbWorld *world)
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
void lb_world_inbox_post(LbWorldInbox *inbox,Eterm exposed,const unsigned char *bytes,size_t size)
{
    inbox_lock(inbox);
    LbWorld *target=inbox->world; void *memory;
    if(!target || size>LB_CALL_QUEUE_LIMIT-inbox->bytes ||
       !engine_allocate(target->engine,sizeof(LbInboxMessage)+size,&memory)) { inbox_unlock(inbox); return; }
    LbInboxMessage *message=memory;
    message->next=NULL; message->exposed=exposed; message->size=size;
    if(size) memcpy(message->bytes,bytes,size);
    if(inbox->tail) inbox->tail->next=message; else inbox->head=message;
    inbox->tail=message; inbox->bytes+=size;
    LbEngine *engine=target->engine;
    int held=engine->serial || !pthread_mutex_trylock(&target->mutex);
    if(!held) { lb_world_schedule(target); inbox_unlock(inbox); return; }
    LbInboxMessage *messages=take_messages(inbox);
    inbox_unlock(inbox);
    deliver_all(target,messages);
    lb_world_schedule(target); /* its receiver is runnable now */
    if(!engine->serial && pthread_mutex_unlock(&target->mutex)) abort();
}
/* Drops a reference under the world lock. The last one marks the world dead;
 * world_leave unlinks and frees it once the lock is released. Only host
 * control drops the last reference: a worker's call completion never does,
 * because the world's host owner or the call's own handle is still live. */
static void world_unref(LbWorld *world)
{
    if(!world->references) abort();
    if(--world->references) return;
    if(!lb_world_host_borrowed(world) || world->owner_live || world->phase!=LB_WORLD_RECLAIMED || world->calls ||
       world->outstanding || world->queued_bytes || world->budgets || world->tasks) abort();
    world->dead=1;
}
void lb_world_destroy_locked(LbWorld *world)
{
    LbEngine *engine=world->engine;
    if(!world->unlinked || world->running) abort();
    /* Bindings hold their target's inbox, not the target, so cycles cannot
     * keep worlds alive and a sender can always tell a target has gone. */
    while(world->bindings) {
        LbWorldBinding *next=world->bindings->next;
        inbox_release_locked(engine,world->bindings->target);
        lb_release(engine->domain,world->bindings); world->bindings=next;
    }
    if(world->inbox) inbox_release_locked(engine,world->inbox); /* closing lets go of it first */
    if(lb_alloc_domain_destroy(&world->domain)!=LB_ALLOC_OK) abort();
    if(pthread_mutex_destroy(&world->mutex)) abort();
    lb_release(engine->domain,world);
}
static LbWorldStatus memory_status(LbWorld *world,LbWorldStatus status)
{
    return status==LB_WORLD_NO_MEMORY && lb_alloc_domain_failure(&world->domain)==LB_ALLOC_LIMIT?
        LB_WORLD_MEMORY_LIMIT:status;
}
LbWorldStatus lb_world_create_with_overrides(LbEngine *engine,const LbResourceOverrides *overrides,LbWorld **out)
{
    LbWorld *world; void *memory; LbCodeStatus status;
    if(!out) return LB_WORLD_INVALID;
    *out=NULL; if(!engine) return LB_WORLD_INVALID;
    if(!lb_engine_is_open(engine)) return LB_WORLD_CLOSED;
    LbResourceLimits limits=engine->limits;
    if(overrides) {
        if((overrides->has_memory!=0 && overrides->has_memory!=1) ||
           (overrides->has_work!=0 && overrides->has_work!=1) ||
           (overrides->has_virtual_time!=0 && overrides->has_virtual_time!=1) ||
           (overrides->virtual_auto_advance!=0 && overrides->virtual_auto_advance!=1) ||
           (overrides->virtual_auto_advance && !overrides->has_virtual_time) ||
           (overrides->has_virtual_time && overrides->virtual_epoch_ms>UINT64_MAX/UINT64_C(1000000)))
            return LB_WORLD_INVALID;
        if(overrides->has_memory) limits.memory_bytes=overrides->memory_bytes;
        if(overrides->has_work) limits.invocation_work=overrides->invocation_work;
    }
    if(!lb_resource_limits_valid(limits)) return LB_WORLD_INVALID;
    /* A serial Engine runs one thing at a time, including world creation. */
    LbEngineLock serial=engine->serial?lb_engine_lock(engine):(LbEngineLock){NULL,0};
    LbEngineLock lock=lb_engine_lock(engine);
    if(lb_alloc_domain_allocate(engine->domain,sizeof(*world),&memory)!=LB_ALLOC_OK) {
        lb_engine_unlock(engine,lock); lb_engine_unlock(engine,serial); return LB_WORLD_NO_MEMORY;
    }
    world=memory; memset(world,0,sizeof(*world)); world->engine=engine; world->limits=limits;
    if(overrides && overrides->has_virtual_time) {
        world->virtual_time=1;
        world->virtual_auto_advance=overrides->virtual_auto_advance;
        world->virtual_epoch_ns=overrides->virtual_epoch_ms*UINT64_C(1000000);
    }
    if(lb_alloc_scope_init(engine->domain,&world->domain,limits.memory_bytes)!=LB_ALLOC_OK) {
        lb_release(engine->domain,world); lb_engine_unlock(engine,lock); lb_engine_unlock(engine,serial);
        return LB_WORLD_RESOURCE_LIMIT;
    }
    lb_engine_unlock(engine,lock);
    if(pthread_mutex_init(&world->mutex,NULL)) {
        lock=lb_engine_lock(engine);
        if(lb_alloc_domain_destroy(&world->domain)!=LB_ALLOC_OK) abort();
        lb_release(engine->domain,world); lb_engine_unlock(engine,lock); lb_engine_unlock(engine,serial);
        return LB_WORLD_NO_MEMORY;
    }
    /* Not yet published: no other thread can reach the world while it loads. */
    world->inbox=inbox_create(engine,world);
    status=world->inbox?lb_code_space_create_in_domain(engine,&world->domain,&world->space):LB_CODE_NO_MEMORY;
    if(status==LB_CODE_OK) status=lb_code_preload(world->space);
    if(status!=LB_CODE_OK) {
        LbWorldStatus result=memory_status(world,code_status(status));
        if(world->space && lb_code_space_destroy(world->space)!=LB_CODE_OK) abort();
        lock=lb_engine_lock(engine);
        if(world->inbox) inbox_release_locked(engine,world->inbox);
        if(lb_alloc_domain_destroy(&world->domain)!=LB_ALLOC_OK) abort();
        if(pthread_mutex_destroy(&world->mutex)) abort();
        lb_release(engine->domain,world); lb_engine_unlock(engine,lock); lb_engine_unlock(engine,serial);
        return result;
    }
    world->references=1; world->owner_live=1; world->phase=LB_WORLD_LOADING;
    lock=lb_engine_lock(engine);
    world->next=engine->worlds; engine->worlds=world; *out=world;
    lb_engine_unlock(engine,lock); lb_engine_unlock(engine,serial); return LB_WORLD_OK;
}
LbWorldStatus lb_world_create(LbEngine *engine,LbWorld **out)
{ return lb_world_create_with_overrides(engine,NULL,out); }
LbWorldStatus lb_world_advance_time(LbWorld *world,uint64_t milliseconds)
{
    if(!world || milliseconds>UINT64_MAX/UINT64_C(1000000)) return LB_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    LbWorldStatus status=LB_WORLD_OK;
    uint64_t delta=milliseconds*UINT64_C(1000000);
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(!world->virtual_time) status=LB_WORLD_INVALID_STATE;
    else if(delta>UINT64_MAX-world->virtual_monotonic_ns ||
            world->virtual_epoch_ns>UINT64_MAX-world->virtual_monotonic_ns-delta)
        status=LB_WORLD_LIMIT;
    else {
        world->virtual_monotonic_ns+=delta;
        lb_world_schedule(world);
    }
    world_leave(world,guard);
    return status;
}
LbWorldStatus lb_world_resource_usage(LbWorld *world,LbWorldResourceUsage *out)
{
    if(!out || !world) return LB_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    LbAllocUsage usage=lb_alloc_domain_usage(&world->domain);
    *out=(LbWorldResourceUsage){world->limits,usage.current,usage.peak,closed(world)};
    world_leave(world,guard); return LB_WORLD_OK;
}
LbWorldStatus lb_world_load_batch_report(LbWorld *world,const LbBytesView *modules,size_t count,
                                               LbWorldLoadReport *report)
{
    return lb_world_load_batch_report_with_policy(world,modules,count,LB_WORLD_ON_LOAD_REJECT,report);
}
LbWorldStatus lb_world_load_batch_report_with_policy(LbWorld *world,const LbBytesView *modules,size_t count,
                                               LbWorldOnLoadPolicy policy,LbWorldLoadReport *report)
{
    LbWorldStatus status; LbCodeInput single,*inputs=NULL; void *memory=NULL; size_t i,bytes;
    LbBeamError error;
    if(report) *report=(LbWorldLoadReport){.stage="arguments"};
    if(!world || !modules || !count ||
       (policy!=LB_WORLD_ON_LOAD_REJECT && policy!=LB_WORLD_ON_LOAD_DEFER_DENIED_NIF)) return LB_WORLD_INVALID;
    if(count>LB_CODE_BATCH_MODULE_LIMIT) return LB_WORLD_LIMIT;
    for(i=0;i<count;++i) if(!modules[i].data || !modules[i].size) return LB_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(world->phase!=LB_WORLD_LOADING) status=LB_WORLD_INVALID_STATE;
    else {
        lb_alloc_domain_begin_operation(&world->domain);
        if(count==1) {
            single=(LbCodeInput){modules[0].data,modules[0].size};
            inputs=&single;
        } else if(!lb_size_mul(count,sizeof(*inputs),&bytes) ||
                  lb_alloc_domain_allocate(&world->domain,bytes,&memory)!=LB_ALLOC_OK) {
            status=memory_status(world,LB_WORLD_NO_MEMORY);
            if(report) report->stage="batch input descriptors";
            goto done;
        } else {
            inputs=memory;
            for(i=0;i<count;++i) inputs[i]=(LbCodeInput){modules[i].data,modules[i].size};
        }
        LbCodeOnLoadPolicy code_policy=policy==LB_WORLD_ON_LOAD_DEFER_DENIED_NIF?
            LB_CODE_ON_LOAD_DEFER_DENIED_NIF:LB_CODE_ON_LOAD_REJECT;
        status=memory_status(world,code_status(lb_code_load_batch_with_policy(
            world->space,inputs,count,code_policy,&error,report)));
        if(memory && lb_alloc_domain_release(&world->domain,memory)!=LB_ALLOC_OK) abort();
    }
done:
    world_leave(world,guard); return status;
}
LbWorldStatus lb_world_load_report(LbWorld *world,LbBytesView bytes,LbWorldLoadReport *report)
{
    return lb_world_load_batch_report(world,&bytes,1,report);
}
LbWorldStatus lb_world_load(LbWorld *world,LbBytesView bytes)
{
    return lb_world_load_report(world,bytes,NULL);
}
static LbWorldStatus atom_status(LbAtomStatus status)
{
    switch(status) {
    case LB_ATOM_OK: return LB_WORLD_OK;
    case LB_ATOM_NO_MEMORY: return LB_WORLD_NO_MEMORY;
    case LB_ATOM_LIMIT: return LB_WORLD_LIMIT;
    case LB_ATOM_NOT_FOUND: return LB_WORLD_NOT_FOUND;
    default: return LB_WORLD_INVALID;
    }
}
static int exposes(const LbWorld *world,Eterm name)
{
    if(!world->inbox) return 0; /* stopped */
    for(const LbWorldExport *entry=world->inbox->exports;entry;entry=entry->next) if(entry->name==name) return 1;
    return 0;
}
const LbWorldBinding *lb_world_binding_find(const LbWorld *world,Eterm local,Uint *cost)
{
    for(const LbWorldBinding *binding=world?world->bindings:NULL;binding;binding=binding->next) {
        if(cost && *cost<UINTPTR_MAX) ++*cost;
        if(binding->local==local) return binding;
    }
    return NULL;
}
LbWorldStatus lb_world_expose(LbWorld *world,LbBytesView name)
{
    if(!world || !name.data || !name.size) return LB_WORLD_INVALID;
    LbEngine *engine=world->engine; LbWorldStatus status; Eterm atom; void *memory;
    WorldGuard guard=world_enter(world);
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(world->phase!=LB_WORLD_LOADING) status=LB_WORLD_INVALID_STATE;
    else if((status=atom_status(lb_atoms_intern(world->space->atoms,name.data,name.size,&atom)))!=LB_WORLD_OK) {}
    else if(atom==am_undefined) status=LB_WORLD_INVALID;
    else if(exposes(world,atom)) status=LB_WORLD_INVALID_STATE;
    else if(!engine_allocate(engine,sizeof(LbWorldExport),&memory)) status=LB_WORLD_NO_MEMORY;
    else {
        LbWorldExport *entry=memory; entry->name=atom; entry->registered=0;
        inbox_lock(world->inbox);
        entry->next=world->inbox->exports; world->inbox->exports=entry;
        inbox_unlock(world->inbox); status=LB_WORLD_OK;
    }
    world_leave(world,guard); return status;
}
LbWorldStatus lb_world_bind(LbWorld *world,LbBytesView local,LbWorld *target,LbBytesView exposed)
{
    if(!world || !target || world==target || !local.data || !local.size || !exposed.data || !exposed.size)
        return LB_WORLD_INVALID;
    /* An inbox is scheduled by its own Engine's workers. */
    if(world->engine!=target->engine) return LB_WORLD_INVALID;
    LbEngine *engine=world->engine; LbWorldStatus status; Eterm name,atom; void *memory;
    /* Host control holds both locks, in address order; workers never hold two
     * world locks while waiting, so this cannot deadlock with them. */
    LbWorld *first=world<target?world:target,*second=world<target?target:world;
    WorldGuard first_guard=world_enter(first),second_guard=world_enter(second);
    if(closed(world) || closed(target)) status=LB_WORLD_CLOSED;
    else if(world->phase!=LB_WORLD_LOADING) status=LB_WORLD_INVALID_STATE;
    else if(lb_atoms_find(target->space->atoms,exposed.data,exposed.size,&name)!=LB_ATOM_OK ||
            !exposes(target,name)) status=LB_WORLD_NOT_FOUND;
    else if((status=atom_status(lb_atoms_intern(world->space->atoms,local.data,local.size,&atom)))!=LB_WORLD_OK) {}
    else if(atom==am_undefined) status=LB_WORLD_INVALID;
    else if(lb_world_binding_find(world,atom,NULL)) status=LB_WORLD_INVALID_STATE;
    else {
        LbEngineLock lock=lb_engine_lock(engine);
        if(lb_alloc_domain_allocate(engine->domain,sizeof(LbWorldBinding),&memory)!=LB_ALLOC_OK) status=LB_WORLD_NO_MEMORY;
        else {
            LbWorldBinding *binding=memory;
            *binding=(LbWorldBinding){world->bindings,atom,name,target->inbox};
            ++target->inbox->references; world->bindings=binding; status=LB_WORLD_OK;
        }
        lb_engine_unlock(engine,lock);
    }
    world_leave(second,second_guard); world_leave(first,first_guard); return status;
}
static LbWorldStatus resolve(LbWorld *world,LbBytesView module,LbBytesView function,LbCodeEntry **entry)
{
    Eterm m,f; LbAtomStatus status;
    status=lb_atoms_find(world->space->atoms,module.data,module.size,&m);
    if(status==LB_ATOM_OK) status=lb_atoms_find(world->space->atoms,function.data,function.size,&f);
    if(status!=LB_ATOM_OK) return status==LB_ATOM_NOT_FOUND?LB_WORLD_NOT_FOUND:LB_WORLD_INVALID;
    return code_status(lb_code_entry_acquire(world->space,m,f,1,entry));
}
static LbWorldStatus admit_locked(LbWorld *world,LbBytesView module,LbBytesView function,
                           LbBytesView input,int starting,LbCall **out)
{
    LbCall *call; LbCodeEntry *entry=NULL; void *memory;
    LbWorldStatus status; LbEngineStatus task_status; size_t charge;
    if(!out) return LB_WORLD_INVALID;
    *out=NULL;
    if(!world) return LB_WORLD_INVALID;
    if(!lb_world_host_borrowed(world)) abort();
    if(closed(world)) { status=LB_WORLD_CLOSED; goto done; }
    if((module.size && !module.data) || (function.size && !function.data) ||
       (input.size && !input.data) || module.size>1020 || function.size>1020) {
        status=LB_WORLD_INVALID; goto done;
    }
    if(input.size>LB_CALL_BYTES_LIMIT) { status=LB_WORLD_LIMIT; goto done; }
    charge=input.size+LB_CALL_BYTES_LIMIT; /* reserve worst-case output before accepting */
    if(world->phase!=(starting?LB_WORLD_LOADING:LB_WORLD_RUNNING)) { status=LB_WORLD_INVALID_STATE; goto done; }
    if(world->references==SIZE_MAX) { status=LB_WORLD_LIMIT; goto done; }
    if(world->outstanding==LB_CALL_COUNT_LIMIT || charge>LB_CALL_QUEUE_LIMIT-world->queued_bytes) {
        status=LB_WORLD_FULL; goto done;
    }
    lb_alloc_domain_begin_operation(&world->domain);
    status=resolve(world,module,function,&entry); if(status!=LB_WORLD_OK) goto done;
    if(!engine_allocate(world->engine,sizeof(*call),&memory)) {
        status=LB_WORLD_NO_MEMORY; goto release_entry;
    }
    call=memory; memset(call,0,sizeof(*call)); call->world=world;
    call->status=LB_WORLD_PENDING; call->owner_live=1; call->slot_held=1; call->charge=charge;
    call->budget=lb_work_budget_create(world);
    if(!call->budget) {
        engine_release(world->engine,call); status=memory_status(world,LB_WORLD_NO_MEMORY); goto release_entry;
    }
    lb_work_domain_borrow(&world->domain,call->budget);
    task_status=lb_task_create_call_locked(world->engine,entry,input,call,&call->task);
    lb_work_domain_borrow(&world->domain,NULL);
    lb_work_domain_clear_failure(&world->domain);
    if(task_status!=LB_ENGINE_OK) {
        lb_work_budget_release(call->budget);
        engine_release(world->engine,call);
        status=lb_alloc_domain_failure(&world->domain)==LB_ALLOC_WORK_LIMIT?LB_WORLD_WORK_LIMIT:
            memory_status(world,task_status==LB_ENGINE_NO_MEMORY?LB_WORLD_NO_MEMORY:LB_WORLD_INVALID); goto release_entry;
    }
    /* Worker publication is protected by the world lock. No fallible work
     * follows; failed start never leaves a half-started world or lost status. */
    call->budget->call=call;
    call->next=world->calls; world->calls=call; ++world->references;
    ++world->outstanding; world->queued_bytes+=charge;
    if(starting) world->phase=LB_WORLD_RUNNING;
    *out=call; status=LB_WORLD_OK;
release_entry:
    lb_code_entry_release(entry);
done:
    return status;
}
static LbWorldStatus admit(LbWorld *world,LbBytesView module,LbBytesView function,
                           LbBytesView input,int starting,LbCall **out)
{
    if(!out) return LB_WORLD_INVALID;
    *out=NULL; if(!world) return LB_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    LbWorldStatus status=admit_locked(world,module,function,input,starting,out);
    world_leave(world,guard); return status;
}
LbWorldStatus lb_world_start_locked(LbWorld *w,LbBytesView m,LbBytesView f,LbBytesView b,LbCall **out)
{ return admit_locked(w,m,f,b,1,out); }
LbWorldStatus lb_world_start(LbWorld *w,LbBytesView m,LbBytesView f,LbBytesView b,LbCall **out)
{ return admit(w,m,f,b,1,out); }
LbWorldStatus lb_world_call(LbWorld *w,LbBytesView m,LbBytesView f,LbBytesView b,LbCall **out)
{ return admit(w,m,f,b,0,out); }

static LbWorldStatus copy_result(LbCall *call,LbProcess *process)
{
    LbBitstringView view; size_t size,source_bits; void *memory;
    if(!lb_bitstring_view(lb_process_result(process),&view) || view.bit_size%8) return LB_WORLD_BAD_RESULT;
    size=view.bit_size/8; if(size>LB_CALL_BYTES_LIMIT) return LB_WORLD_LIMIT;
    if(!size) return LB_WORLD_OK;
    if(!lb_work_domain_charge(&call->world->domain,lb_work_bulk_units(size))) return LB_WORLD_WORK_LIMIT;
    if(lb_alloc_domain_allocate(&call->world->domain,size,&memory)!=LB_ALLOC_OK)
        return lb_alloc_domain_failure(&call->world->domain)==LB_ALLOC_WORK_LIMIT?LB_WORLD_WORK_LIMIT:
            memory_status(call->world,LB_WORLD_NO_MEMORY);
    call->bytes=memory; call->size=size;
    /* Valid owned views fit their backing binary. Treat broken internal
     * metadata as an invariant violation, not a successful truncated reply. */
    if(!lb_size_add(view.bit_offset,view.bit_size,&source_bits) || source_bits>SIZE_MAX-7 ||
       !lb_bits_copy(view.data,(source_bits+7)/8,view.bit_offset,
                     call->bytes,size,0,view.bit_size)) abort();
    return LB_WORLD_OK;
}
void lb_call_complete(LbCall *call,LbProcess *process,LbTaskStatus status)
{
    LbWorld *world=call->world;
    if(call->status!=LB_WORLD_PENDING || world->queued_bytes<call->charge) abort();
    world->queued_bytes-=call->charge; call->charge=0;
    switch(status) {
    case LB_TASK_DONE: call->status=call->owner_live?copy_result(call,process):LB_WORLD_OK; break;
    case LB_TASK_EXCEPTION: call->status=LB_WORLD_EXCEPTION; break;
    case LB_TASK_NO_MEMORY: call->status=LB_WORLD_NO_MEMORY; break;
    case LB_TASK_MEMORY_LIMIT: call->status=LB_WORLD_MEMORY_LIMIT; break;
    case LB_TASK_WORK_LIMIT: call->status=LB_WORLD_WORK_LIMIT; break;
    case LB_TASK_LIMIT: call->status=LB_WORLD_RESOURCE_LIMIT; break;
    case LB_TASK_CAPABILITY_DENIED:
        assert(call->budget && call->budget->capability_failure);
        call->capability_failure=call->budget->capability_failure;
        call->status=LB_WORLD_CAPABILITY_DENIED; break;
    case LB_TASK_REFUSED: call->status=LB_WORLD_EXECUTION_REFUSED; break;
    case LB_TASK_ENVIRONMENT: call->status=LB_WORLD_ENVIRONMENT; break;
    case LB_TASK_CANCELLED: call->status=LB_WORLD_CANCELLED; break;
    default: abort();
    }
    if((call->status==LB_WORLD_WORK_LIMIT && world->domain.failed_work && call->budget!=world->domain.failed_work) ||
       (call->status==LB_WORLD_MEMORY_LIMIT && world->domain.work && call->budget!=world->domain.work))
        call->status=LB_WORLD_CANCELLED; // Failure belongs to the causally selected sender, not this other root.
    if(call->budget) call->budget->call=NULL; // No later background failure rewrites a terminal reply.
    call->charge=call->size;
    if(call->charge>LB_CALL_QUEUE_LIMIT-world->queued_bytes) abort();
    world->queued_bytes+=call->charge;
}
static void release_payload(LbCall *call)
{
    LbWorld *world=call->world;
    lb_release(&world->domain,call->bytes); call->bytes=NULL; call->size=0;
    if(call->charge>world->queued_bytes) abort();
    world->queued_bytes-=call->charge; call->charge=0;
    if(call->slot_held) {
        if(!world->outstanding) abort(); --world->outstanding; call->slot_held=0;
    }
    lb_work_budget_release(call->budget); call->budget=NULL;
}
void lb_call_discard_completed(LbCall *call)
{
    LbWorld *world=call->world; LbCall **link;
    if(call->owner_live || call->status==LB_WORLD_PENDING || call->task) abort();
    for(link=&world->calls;*link && *link!=call;link=&(*link)->next) {}
    if(!*link) abort(); *link=call->next;
    release_payload(call); engine_release(world->engine,call); world_unref(world);
}
LbWorldStatus lb_call_poll(LbCall *call,LbBytesView *out)
{
    LbWorldStatus status;
    if(!out) return LB_WORLD_INVALID;
    *out=(LbBytesView){NULL,0}; if(!call) return LB_WORLD_INVALID;
    LbWorld *world=call->world; WorldGuard guard=world_enter(world);
    status=call->consumed?LB_WORLD_CLOSED:call->status;
    if(status==LB_WORLD_OK) *out=(LbBytesView){call->bytes,call->size};
    world_leave(world,guard); return status;
}
const LbCapabilityFailure *lb_call_capability_failure(LbCall *call)
{
    if(!call) return NULL;
    LbWorld *world=call->world; WorldGuard guard=world_enter(world);
    const LbCapabilityFailure *failure=(!call->consumed && call->status==LB_WORLD_CAPABILITY_DENIED)
        ?call->capability_failure:NULL;
    world_leave(world,guard);
    return failure;
}
LbWorldStatus lb_call_consume(LbCall *call)
{
    LbWorldStatus status;
    if(!call) return LB_WORLD_INVALID;
    LbWorld *world=call->world; WorldGuard guard=world_enter(world);
    if(call->consumed) status=LB_WORLD_CLOSED;
    else if(call->status==LB_WORLD_PENDING) status=LB_WORLD_PENDING;
    else {
        release_payload(call); call->consumed=1;
        lb_task_release_locked(call->task); call->task=NULL; status=LB_WORLD_OK;
    }
    world_leave(world,guard); return status;
}
LbWorldStatus lb_call_cancel_locked(LbCall *call)
{
    if(!call) return LB_WORLD_INVALID;
    if(!lb_world_host_borrowed(call->world)) abort();
    LbWorldStatus status=call->consumed?LB_WORLD_CLOSED:
        (call->status==LB_WORLD_PENDING?LB_WORLD_OK:LB_WORLD_INVALID_STATE);
    if(status==LB_WORLD_OK) lb_task_cancel_family_locked(call->budget,LB_TASK_CANCELLED);
    return status;
}
LbWorldStatus lb_call_cancel(LbCall *call)
{
    if(!call) return LB_WORLD_INVALID;
    LbWorld *world=call->world; WorldGuard guard=world_enter(world);
    LbWorldStatus status=lb_call_cancel_locked(call);
    world_leave(world,guard); return status;
}
void lb_call_release(LbCall *call)
{
    if(!call) return;
    LbWorld *world=call->world; WorldGuard guard=world_enter(world);
    if(!call->owner_live) abort(); call->owner_live=0;
    if(call->status!=LB_WORLD_PENDING) {
        lb_task_release_locked(call->task); call->task=NULL; lb_call_discard_completed(call);
    } /* A dropped pending handle does not cancel accepted guest work. */
    world_leave(world,guard);
}

static void retire_one(LbWorld *world)
{
    if(world->space->modules) {
        /* A single eagerly-published batch may contain mutual import cycles;
         * retire its closed namespace as one group after every user has drained. */
        if(lb_code_unload_all(world->space)!=LB_CODE_OK) abort();
        return;
    }
    if(lb_code_space_destroy(world->space)!=LB_CODE_OK) abort();
    world->space=NULL; world->phase=LB_WORLD_RECLAIMED;
}
void lb_world_retire_step(LbWorld *world)
{
    if(world->phase==LB_WORLD_STOPPING) retire_one(world);
}
static void close_admission(LbWorld *world)
{
    LbCall *call,*next;
    world->phase=LB_WORLD_STOPPING;
    inbox_close(world);
    lb_timer_cancel_world(world);
    for(call=world->calls;call;call=next) {
        next=call->next;
        if(call->status==LB_WORLD_PENDING) lb_task_cancel_locked(call->task);
    }
    lb_task_cancel_world_children_locked(world);
    if(!world->engine->worker_started)
        while(world->phase!=LB_WORLD_RECLAIMED) retire_one(world);
    else lb_world_schedule(world); /* a worker retires it */
}
void lb_world_close_for_limit_locked(LbWorld *world)
{ if(!closed(world)) close_admission(world); }
LbWorldStatus lb_world_stop_locked(LbWorld *world,LbReclamation **out)
{
    LbReclamation *reclamation; void *memory; LbWorldStatus status;
    if(!out) return LB_WORLD_INVALID;
    *out=NULL; if(!world) return LB_WORLD_INVALID;
    if(!lb_world_host_borrowed(world)) abort();
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(world->references==SIZE_MAX) status=LB_WORLD_LIMIT;
    else if(!engine_allocate(world->engine,sizeof(*reclamation),&memory))
        status=LB_WORLD_NO_MEMORY;
    else {
        reclamation=memory; reclamation->world=world; reclamation->consumed=0; ++world->references;
        close_admission(world); *out=reclamation; status=LB_WORLD_OK;
    }
    return status;
}
LbWorldStatus lb_world_stop(LbWorld *world,LbReclamation **out)
{
    if(!out) return LB_WORLD_INVALID;
    *out=NULL; if(!world) return LB_WORLD_INVALID;
    WorldGuard guard=world_enter(world);
    LbWorldStatus status=lb_world_stop_locked(world,out);
    world_leave(world,guard); return status;
}
void lb_world_release(LbWorld *world)
{
    if(!world) return;
    WorldGuard guard=world_enter(world);
    if(!world->owner_live) abort();
    if(!closed(world)) close_admission(world);
    /* Destruction cannot strand an orphan world waiting for another host wait.
     * All guest processes are at a safepoint; this is cleanup, not host execution. */
    while(world->phase!=LB_WORLD_RECLAIMED) retire_one(world);
    world->owner_live=0; world_unref(world); world_leave(world,guard);
}
LbWorldStatus lb_reclamation_poll(LbReclamation *reclamation)
{
    LbWorldStatus status;
    if(!reclamation) return LB_WORLD_INVALID;
    LbWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    status=reclamation->consumed?LB_WORLD_CLOSED:
        (world->phase==LB_WORLD_RECLAIMED?LB_WORLD_OK:LB_WORLD_PENDING);
    world_leave(world,guard); return status;
}
LbWorldStatus lb_reclamation_consume(LbReclamation *reclamation)
{
    LbWorldStatus status;
    if(!reclamation) return LB_WORLD_INVALID;
    LbWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    status=reclamation->consumed?LB_WORLD_CLOSED:
        (world->phase==LB_WORLD_RECLAIMED?LB_WORLD_OK:LB_WORLD_PENDING);
    if(status==LB_WORLD_OK) reclamation->consumed=1;
    world_leave(world,guard); return status;
}
void lb_reclamation_release(LbReclamation *reclamation)
{
    if(!reclamation) return;
    LbWorld *world=reclamation->world; WorldGuard guard=world_enter(world);
    engine_release(world->engine,reclamation); world_unref(world); world_leave(world,guard);
}
