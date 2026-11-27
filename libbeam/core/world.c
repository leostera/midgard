/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * C-owned world/admission/completion state over the real loader and worker.
 */
#include "world_internal.h"
#include "timer.h"
#include "binary.h"
#include "bit_copy.h"
#include "work_budget_internal.h"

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
static void release_names(LbWorld *world)
{
    LbEngine *engine=world->engine;
    /* Bindings never retain their target, so cycles cannot keep worlds alive;
     * instead a freed world unhooks every binding that still names it. */
    for(LbWorld *other=engine->worlds;other;other=other->next)
        for(LbWorldBinding *binding=other->bindings;binding;binding=binding->next)
            if(binding->target==world) binding->target=NULL;
    while(world->exports) {
        LbWorldExport *next=world->exports->next;
        lb_release(engine->domain,world->exports); world->exports=next;
    }
    while(world->bindings) {
        LbWorldBinding *next=world->bindings->next;
        lb_release(engine->domain,world->bindings); world->bindings=next;
    }
}
static void world_unref(LbWorld *world)
{
    LbEngine *engine=world->engine;
    LbWorld **link;
    if(!world->references) abort();
    if(--world->references) return;
    if(!engine->control_borrow || world->owner_live || world->phase!=LB_WORLD_RECLAIMED || world->calls ||
       world->outstanding || world->queued_bytes || world->budgets) abort();
    for(link=&engine->worlds;*link && *link!=world;link=&(*link)->next) {}
    if(!*link) abort();
    *link=world->next;
    release_names(world);
    if(lb_alloc_domain_destroy(&world->domain)!=LB_ALLOC_OK) abort();
    lb_release(engine->domain,world);
    /* Host callers still hold the Engine control borrow. Worker completion
     * cannot remove the final world reference: its host owner remains live. */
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
    lb_engine_enter(engine);
    if(lb_alloc_domain_allocate(engine->domain,sizeof(*world),&memory)!=LB_ALLOC_OK) {
        lb_engine_leave(engine); return LB_WORLD_NO_MEMORY;
    }
    world=memory; memset(world,0,sizeof(*world)); world->engine=engine; world->limits=limits;
    if(overrides && overrides->has_virtual_time) {
        world->virtual_time=1;
        world->virtual_auto_advance=overrides->virtual_auto_advance;
        world->virtual_epoch_ns=overrides->virtual_epoch_ms*UINT64_C(1000000);
    }
    if(lb_alloc_scope_init(engine->domain,&world->domain,limits.memory_bytes)!=LB_ALLOC_OK) {
        lb_release(engine->domain,world); lb_engine_leave(engine); return LB_WORLD_RESOURCE_LIMIT;
    }
    status=lb_code_space_create_in_domain(engine,&world->domain,&world->space);
    if(status==LB_CODE_OK) status=lb_code_preload(world->space);
    if(status!=LB_CODE_OK) {
        LbWorldStatus result=memory_status(world,code_status(status));
        if(world->space && lb_code_space_destroy(world->space)!=LB_CODE_OK) abort();
        if(lb_alloc_domain_destroy(&world->domain)!=LB_ALLOC_OK) abort();
        lb_release(engine->domain,world); lb_engine_leave(engine); return result;
    }
    world->references=1; world->owner_live=1; world->phase=LB_WORLD_LOADING;
    world->next=engine->worlds; engine->worlds=world; *out=world;
    lb_engine_leave(engine); return LB_WORLD_OK;
}
LbWorldStatus lb_world_create(LbEngine *engine,LbWorld **out)
{ return lb_world_create_with_overrides(engine,NULL,out); }
LbWorldStatus lb_world_advance_time(LbWorld *world,uint64_t milliseconds)
{
    if(!world || milliseconds>UINT64_MAX/UINT64_C(1000000)) return LB_WORLD_INVALID;
    LbEngine *engine=world->engine;
    lb_engine_enter(engine);
    LbWorldStatus status=LB_WORLD_OK;
    uint64_t delta=milliseconds*UINT64_C(1000000);
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(!world->virtual_time) status=LB_WORLD_INVALID_STATE;
    else if(delta>UINT64_MAX-world->virtual_monotonic_ns ||
            world->virtual_epoch_ns>UINT64_MAX-world->virtual_monotonic_ns-delta)
        status=LB_WORLD_LIMIT;
    else {
        world->virtual_monotonic_ns+=delta;
        if(engine->worker_started && pthread_cond_signal(&engine->wake)) abort();
    }
    lb_engine_leave(engine);
    return status;
}
LbWorldStatus lb_world_resource_usage(LbWorld *world,LbWorldResourceUsage *out)
{
    if(!out || !world) return LB_WORLD_INVALID;
    lb_engine_enter(world->engine);
    LbAllocUsage usage=lb_alloc_domain_usage(&world->domain);
    *out=(LbWorldResourceUsage){world->limits,usage.current,usage.peak,closed(world)};
    lb_engine_leave(world->engine); return LB_WORLD_OK;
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
    lb_engine_enter(world->engine);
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
    lb_engine_leave(world->engine); return status;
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
    for(const LbWorldExport *entry=world->exports;entry;entry=entry->next) if(entry->name==name) return 1;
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
    lb_engine_enter(engine);
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(world->phase!=LB_WORLD_LOADING) status=LB_WORLD_INVALID_STATE;
    else if((status=atom_status(lb_atoms_intern(world->space->atoms,name.data,name.size,&atom)))!=LB_WORLD_OK) {}
    else if(atom==am_undefined) status=LB_WORLD_INVALID;
    else if(exposes(world,atom)) status=LB_WORLD_INVALID_STATE;
    else if(lb_alloc_domain_allocate(engine->domain,sizeof(LbWorldExport),&memory)!=LB_ALLOC_OK) status=LB_WORLD_NO_MEMORY;
    else {
        LbWorldExport *entry=memory; entry->name=atom; entry->next=world->exports;
        world->exports=entry; status=LB_WORLD_OK;
    }
    lb_engine_leave(engine); return status;
}
LbWorldStatus lb_world_bind(LbWorld *world,LbBytesView local,LbWorld *target,LbBytesView exposed)
{
    if(!world || !target || world==target || !local.data || !local.size || !exposed.data || !exposed.size)
        return LB_WORLD_INVALID;
    /* Delivery runs on the one worker that serializes both worlds. */
    if(world->engine!=target->engine) return LB_WORLD_INVALID;
    LbEngine *engine=world->engine; LbWorldStatus status; Eterm name,atom; void *memory;
    lb_engine_enter(engine);
    if(closed(world) || closed(target)) status=LB_WORLD_CLOSED;
    else if(world->phase!=LB_WORLD_LOADING) status=LB_WORLD_INVALID_STATE;
    else if(lb_atoms_find(target->space->atoms,exposed.data,exposed.size,&name)!=LB_ATOM_OK ||
            !exposes(target,name)) status=LB_WORLD_NOT_FOUND;
    else if((status=atom_status(lb_atoms_intern(world->space->atoms,local.data,local.size,&atom)))!=LB_WORLD_OK) {}
    else if(atom==am_undefined) status=LB_WORLD_INVALID;
    else if(lb_world_binding_find(world,atom,NULL)) status=LB_WORLD_INVALID_STATE;
    else if(lb_alloc_domain_allocate(engine->domain,sizeof(LbWorldBinding),&memory)!=LB_ALLOC_OK) status=LB_WORLD_NO_MEMORY;
    else {
        LbWorldBinding *binding=memory;
        *binding=(LbWorldBinding){world->bindings,atom,name,target};
        world->bindings=binding; status=LB_WORLD_OK;
    }
    lb_engine_leave(engine); return status;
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
    if(!world->engine->control_borrow) abort();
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
    if(lb_alloc_domain_allocate(world->engine->domain,sizeof(*call),&memory)!=LB_ALLOC_OK) {
        status=LB_WORLD_NO_MEMORY; goto release_entry;
    }
    call=memory; memset(call,0,sizeof(*call)); call->world=world;
    call->status=LB_WORLD_PENDING; call->owner_live=1; call->slot_held=1; call->charge=charge;
    call->budget=lb_work_budget_create(world);
    if(!call->budget) {
        lb_release(world->engine->domain,call); status=memory_status(world,LB_WORLD_NO_MEMORY); goto release_entry;
    }
    lb_work_domain_borrow(&world->domain,call->budget);
    task_status=lb_task_create_call_locked(world->engine,entry,input,call,&call->task);
    lb_work_domain_borrow(&world->domain,NULL);
    lb_work_domain_clear_failure(&world->domain);
    if(task_status!=LB_ENGINE_OK) {
        lb_work_budget_release(call->budget);
        lb_release(world->engine->domain,call);
        status=lb_alloc_domain_failure(&world->domain)==LB_ALLOC_WORK_LIMIT?LB_WORLD_WORK_LIMIT:
            memory_status(world,task_status==LB_ENGINE_NO_MEMORY?LB_WORLD_NO_MEMORY:LB_WORLD_INVALID); goto release_entry;
    }
    /* Worker publication is protected by the same mutex. No fallible work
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
    lb_engine_enter(world->engine);
    LbWorldStatus status=admit_locked(world,module,function,input,starting,out);
    lb_engine_leave(world->engine); return status;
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
    release_payload(call); lb_release(world->engine->domain,call); world_unref(world);
}
LbWorldStatus lb_call_poll(LbCall *call,LbBytesView *out)
{
    LbWorldStatus status;
    if(!out) return LB_WORLD_INVALID;
    *out=(LbBytesView){NULL,0}; if(!call) return LB_WORLD_INVALID;
    lb_engine_enter(call->world->engine);
    status=call->consumed?LB_WORLD_CLOSED:call->status;
    if(status==LB_WORLD_OK) *out=(LbBytesView){call->bytes,call->size};
    lb_engine_leave(call->world->engine); return status;
}
const LbCapabilityFailure *lb_call_capability_failure(LbCall *call)
{
    if(!call) return NULL;
    lb_engine_enter(call->world->engine);
    const LbCapabilityFailure *failure=(!call->consumed && call->status==LB_WORLD_CAPABILITY_DENIED)
        ?call->capability_failure:NULL;
    lb_engine_leave(call->world->engine);
    return failure;
}
LbWorldStatus lb_call_consume(LbCall *call)
{
    LbWorldStatus status; LbEngine *engine;
    if(!call) return LB_WORLD_INVALID;
    engine=call->world->engine; lb_engine_enter(engine);
    if(call->consumed) status=LB_WORLD_CLOSED;
    else if(call->status==LB_WORLD_PENDING) status=LB_WORLD_PENDING;
    else {
        release_payload(call); call->consumed=1;
        lb_task_release_locked(call->task); call->task=NULL; status=LB_WORLD_OK;
    }
    lb_engine_leave(engine); return status;
}
LbWorldStatus lb_call_cancel_locked(LbCall *call)
{
    if(!call) return LB_WORLD_INVALID;
    if(!call->world->engine->control_borrow) abort();
    LbWorldStatus status=call->consumed?LB_WORLD_CLOSED:
        (call->status==LB_WORLD_PENDING?LB_WORLD_OK:LB_WORLD_INVALID_STATE);
    if(status==LB_WORLD_OK) lb_task_cancel_family_locked(call->budget,LB_TASK_CANCELLED);
    return status;
}
LbWorldStatus lb_call_cancel(LbCall *call)
{
    if(!call) return LB_WORLD_INVALID;
    LbEngine *engine=call->world->engine; lb_engine_enter(engine);
    LbWorldStatus status=lb_call_cancel_locked(call);
    lb_engine_leave(engine); return status;
}
void lb_call_release(LbCall *call)
{
    LbEngine *engine;
    if(!call) return;
    engine=call->world->engine; lb_engine_enter(engine);
    if(!call->owner_live) abort(); call->owner_live=0;
    if(call->status!=LB_WORLD_PENDING) {
        lb_task_release_locked(call->task); call->task=NULL; lb_call_discard_completed(call);
    } /* A dropped pending handle does not cancel accepted guest work. */
    lb_engine_leave(engine);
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
int lb_world_retire_step(LbEngine *engine)
{
    LbWorld *world; int progress=0;
    for(world=engine->worlds;world;world=world->next)
        if(world->phase==LB_WORLD_STOPPING) { retire_one(world); progress=1; }
    return progress;
}
static void close_admission(LbWorld *world)
{
    LbCall *call,*next;
    world->phase=LB_WORLD_STOPPING;
    lb_timer_cancel_world(world);
    for(call=world->calls;call;call=next) {
        next=call->next;
        if(call->status==LB_WORLD_PENDING) lb_task_cancel_locked(call->task);
    }
    lb_task_cancel_world_children_locked(world);
    if(!world->engine->worker_started)
        while(world->phase!=LB_WORLD_RECLAIMED) retire_one(world);
    else if(pthread_cond_signal(&world->engine->wake)) abort();
}
void lb_world_close_for_limit_locked(LbWorld *world)
{ if(!closed(world)) close_admission(world); }
LbWorldStatus lb_world_stop_locked(LbWorld *world,LbReclamation **out)
{
    LbReclamation *reclamation; void *memory; LbWorldStatus status;
    if(!out) return LB_WORLD_INVALID;
    *out=NULL; if(!world) return LB_WORLD_INVALID;
    if(!world->engine->control_borrow) abort();
    if(closed(world)) status=LB_WORLD_CLOSED;
    else if(world->references==SIZE_MAX) status=LB_WORLD_LIMIT;
    else if(lb_alloc_domain_allocate(world->engine->domain,sizeof(*reclamation),&memory)!=LB_ALLOC_OK)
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
    lb_engine_enter(world->engine);
    LbWorldStatus status=lb_world_stop_locked(world,out);
    lb_engine_leave(world->engine); return status;
}
void lb_world_release(LbWorld *world)
{
    LbEngine *engine;
    if(!world) return;
    engine=world->engine; lb_engine_enter(engine);
    if(!world->owner_live) abort();
    if(!closed(world)) close_admission(world);
    /* Destruction cannot strand an orphan world waiting for another host wait.
     * All guest processes are at a safepoint; this is cleanup, not host execution. */
    while(world->phase!=LB_WORLD_RECLAIMED) retire_one(world);
    world->owner_live=0; world_unref(world); lb_engine_leave(engine);
}
LbWorldStatus lb_reclamation_poll(LbReclamation *reclamation)
{
    LbWorldStatus status;
    if(!reclamation) return LB_WORLD_INVALID;
    lb_engine_enter(reclamation->world->engine);
    status=reclamation->consumed?LB_WORLD_CLOSED:
        (reclamation->world->phase==LB_WORLD_RECLAIMED?LB_WORLD_OK:LB_WORLD_PENDING);
    lb_engine_leave(reclamation->world->engine); return status;
}
LbWorldStatus lb_reclamation_consume(LbReclamation *reclamation)
{
    LbWorldStatus status;
    if(!reclamation) return LB_WORLD_INVALID;
    lb_engine_enter(reclamation->world->engine);
    status=reclamation->consumed?LB_WORLD_CLOSED:
        (reclamation->world->phase==LB_WORLD_RECLAIMED?LB_WORLD_OK:LB_WORLD_PENDING);
    if(status==LB_WORLD_OK) reclamation->consumed=1;
    lb_engine_leave(reclamation->world->engine); return status;
}
void lb_reclamation_release(LbReclamation *reclamation)
{
    LbWorld *world; LbEngine *engine;
    if(!reclamation) return;
    world=reclamation->world; engine=world->engine; lb_engine_enter(engine);
    lb_release(engine->domain,reclamation); world_unref(world); lb_engine_leave(engine);
}
