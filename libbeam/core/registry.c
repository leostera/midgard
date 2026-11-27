/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * register.c atom-index hash/equality and process association; hash.c chained
 * buckets. Engine serialization replaces global registry/process lock retries.
 * Fixed bucket storage is an owned-profile adaptation, not a registry quota.
 */
#include "registry.h"
#include "process_internal.h"
#include "world_internal.h"
#define REGISTRY_BUCKETS 64
struct BeamRegisteredProcess {
    struct BeamRegisteredProcess *next;
    Uint hash;
    Eterm name;
    BeamProcess *process;
    struct BeamRegisteredProcess *previous;
    void *port; /* native RegProc alternative, never admitted by this profile */
};
_Static_assert(offsetof(BeamRegisteredProcess,name)==2*sizeof(Eterm),"native HashBucket prefix");
struct BeamRegistry { BeamRegisteredProcess *bucket[REGISTRY_BUCKETS]; size_t count; };
static size_t bucket(Eterm name)
{
    /* Native hash_get_slot Fibonacci mapping, selected 64-bucket profile. */
    Uint hash=atom_val(name); hash^=hash>>58;
    return (UINT64_C(11400714819323198485)*hash)>>58;
}
BeamProcess *beam_registry_lookup(BeamCodeSpace *space,Eterm name,Uint *cost)
{
    if(!space || !space->registry || !is_atom(name)) return NULL;
    for(BeamRegisteredProcess *r=space->registry->bucket[bucket(name)];r;r=r->next) {
        if(!beam_work_domain_charge(space->domain,1)) return NULL;
        if(cost && *cost<UINTPTR_MAX) ++*cost;
        if(r->name==name) return r->process;
    }
    return NULL;
}
BeamProcessStatus beam_registry_register(BeamProcess *caller,Eterm name,Eterm pid)
{
    BeamCodeSpace *space=caller->entry_module->space;
    if(!is_atom(name) || name==am_undefined || !is_internal_pid(pid)) return BEAM_PROCESS_EXCEPTION;
    BeamProcess *target=beam_pid_lookup(space->pids,pid);
    if(!target || target->registered || beam_registry_lookup(space,name,&caller->last_native_cost)) return BEAM_PROCESS_EXCEPTION;
    /* A bound name already means a process in another world. */
    if(beam_world_binding_find(caller->world,name,&caller->last_native_cost)) return BEAM_PROCESS_EXCEPTION;
    if(beam_alloc_domain_failure(space->domain)==BEAM_ALLOC_WORK_LIMIT) return BEAM_PROCESS_WORK_LIMIT;
    BeamRegistry *registry=space->registry; int fresh=!registry; void *memory;
    if(fresh) {
        if(beam_alloc_domain_allocate(space->domain,sizeof(*registry),&memory)!=BEAM_ALLOC_OK) return BEAM_PROCESS_NO_MEMORY;
        registry=memory; memset(registry,0,sizeof(*registry));
        caller->last_native_cost+=REGISTRY_BUCKETS/16;
    }
    if(beam_alloc_domain_allocate(space->domain,sizeof(BeamRegisteredProcess),&memory)!=BEAM_ALLOC_OK) {
        if(fresh && beam_alloc_domain_release(space->domain,registry)!=BEAM_ALLOC_OK) abort();
        return BEAM_PROCESS_NO_MEMORY;
    }
    BeamRegisteredProcess *r=memory;
    r->hash=atom_val(name); r->name=name; r->process=target; r->port=NULL;
    r->previous=NULL; r->next=registry->bucket[bucket(name)];
    if(r->next) r->next->previous=r;
    /* A published name is reachable by later independent invocations. */
    beam_work_budget_escape(caller->work_active); beam_work_budget_escape(target->work_birth);
    /* No allocation or interpreter re-entry after either association publishes. */
    registry->bucket[bucket(name)]=r; ++registry->count;
    target->registered=r; space->registry=registry;
    beam_world_note_registered(target->world,name,1); /* senders in other worlds see it now */
    return BEAM_PROCESS_READY;
}
BeamProcessStatus beam_registry_names(BeamProcess *p,Eterm *out)
{
    BeamCodeSpace *space=p->entry_module->space;
    BeamRegistry *registry=space->registry;
    size_t count=registry?registry->count:0,words,need,work=1;
    *out=THE_NON_VALUE; p->last_native_cost=0;
    if(!beam_size_mul(count,2,&words) || !beam_size_add(words,p->heap_reserved,&need)) return BEAM_PROCESS_LIMIT;
    if(registry && (!beam_size_mul(count,3,&work) || !beam_size_add(work,1+REGISTRY_BUCKETS,&work))) return BEAM_PROCESS_LIMIT;
    if(!beam_work_domain_charge(space->domain,work)) return BEAM_PROCESS_WORK_LIMIT;
    p->last_native_cost=work;
    if(!count) { *out=NIL; return BEAM_PROCESS_READY; }
    size_t before=p->collections;
    if(!beam_heap_reserve(p,need,0)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(space->domain);
        return cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    /* GC moves guest terms, never these serialized registry associations or
     * their atom names. No allocation/re-entry after reserving the full list. */
    Eterm result=NIL; size_t visited=0;
    for(size_t i=0;i<REGISTRY_BUCKETS;++i) for(BeamRegisteredProcess *r=registry->bucket[i];r;r=r->next) {
        if(visited==count) abort();
        result=CONS(p->htop,r->name,result); p->htop+=2; ++visited;
    }
    if(visited!=count) abort();
    *out=result; return BEAM_PROCESS_READY;
}
void beam_registry_remove(BeamProcess *p)
{
    BeamRegisteredProcess *r=p->registered;
    if(!r) return;
    BeamCodeSpace *space=p->entry_module->space; BeamRegistry *registry=space->registry;
    if(r->previous) r->previous->next=r->next;
    else {
        BeamRegisteredProcess **head=&registry->bucket[bucket(r->name)];
        if(*head!=r) abort(); *head=r->next;
    }
    if(r->next) r->next->previous=r->previous;
    if(!registry->count) abort(); p->registered=NULL; --registry->count;
    beam_world_note_registered(p->world,r->name,-1);
    if(beam_alloc_domain_release(space->domain,r)!=BEAM_ALLOC_OK) abort();
    if(!registry->count) {
        space->registry=NULL;
        if(beam_alloc_domain_release(space->domain,registry)!=BEAM_ALLOC_OK) abort();
    }
}
