/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Namespace-local process aliases with stable, moving-heap-independent identity.
 */
#include "alias.h"
#include "process_internal.h"
#include "reference.h"
#include "alloc_internal.h"
#include "work_budget_internal.h"

BeamAlias *beam_alias_lookup(BeamCodeSpace *space,Eterm value,Uint *work)
{
    const BeamOrdinaryRef *ref=beam_reference(value);
    if(!space || !ref) return NULL;
    for(BeamAlias *alias=space->aliases;alias;alias=alias->next) {
        if(!beam_work_domain_charge(space->domain,1)) return NULL;
        if(work) ++*work;
        if(!memcmp(alias->reference,ref->num,sizeof(alias->reference))) return alias;
    }
    return NULL;
}
void beam_alias_deactivate(BeamAlias *alias)
{ if(alias) alias->active=0; }
void beam_alias_deactivate_process(BeamProcess *p)
{
    if(!p) return;
    for(BeamAlias *alias=p->entry_module->space->aliases;alias;alias=alias->next)
        if(alias->owner==p) alias->active=0;
}
void beam_alias_space_destroy(BeamCodeSpace *space)
{
    BeamAlias *alias=space->aliases; space->aliases=NULL;
    while(alias) { BeamAlias *next=alias->next; beam_release(space->domain,alias); alias=next; }
}
static Eterm create_alias(BeamProcess *p,int reply)
{
    BeamCodeSpace *space=p->entry_module->space; BeamAllocDomain *domain=space->domain;
    p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!p->world || !p->running) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    if(p->entry_module->space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t needed,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS,p->heap_reserved,&needed)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(domain,BEAM_REF_WORDS+1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=BEAM_REF_WORDS+1;
    if(!beam_heap_reserve(p,needed,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    void *memory;
    if(beam_alloc_domain_allocate(domain,sizeof(BeamAlias),&memory)!=BEAM_ALLOC_OK) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    BeamAlias *alias=memory; memset(alias,0,sizeof(*alias));
    Eterm reference=beam_reference_write(p->htop,p->entry_module->space->reference_counter);
    const BeamOrdinaryRef *ref=beam_reference(reference);
    memcpy(alias->reference,ref->num,sizeof(alias->reference));
    alias->space=space; alias->owner=p; alias->active=1; alias->reply=reply;
    alias->next=space->aliases; space->aliases=alias;
    p->htop+=BEAM_REF_WORDS; ++p->entry_module->space->reference_counter;
    return reference;
}
Eterm beam_bif_alias_0(BeamProcess *p,Eterm *args,const Uint *pc)
{ (void)args; (void)pc; return create_alias(p,0); }
Eterm beam_bif_alias_1(BeamProcess *p,Eterm *args,const Uint *pc)
{
    (void)pc; BeamCodeSpace *space=p->entry_module->space; Eterm tail=args[0];
    int reply=0; size_t count=0; p->last_native_cost=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++count>64) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
        Eterm option=CAR(list_val(tail)); tail=CDR(list_val(tail)); ++p->last_native_cost;
        if(option==am_reply) reply=1;
        else if(option==am_explicit_unalias) { /* explicit cleanup is the default */ }
        else if(option==am_priority) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
        else { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    }
    if(!is_nil(tail)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    return create_alias(p,reply);
}
Eterm beam_bif_unalias_1(BeamProcess *p,Eterm *args,const Uint *pc)
{
    (void)pc; BeamCodeSpace *space=p->entry_module->space; p->last_native_cost=1;
    if(!beam_work_domain_charge(space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    BeamAlias *alias=beam_alias_lookup(space,args[0],&p->last_native_cost);
    if(beam_alloc_domain_failure(space->domain)==BEAM_ALLOC_WORK_LIMIT) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!alias || !alias->active || alias->owner!=p) return am_false;
    beam_alias_deactivate(alias); return am_true;
}
