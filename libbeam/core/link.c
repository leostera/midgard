/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2017-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Local symmetric link halves, adapted from erl_monitor_link.h. The Engine
 * serializes membership; a single domain allocation owns both halves.
 */
#include "link.h"
#include "process_internal.h"
#include "exit_signal.h"
#include "stacktrace.h"
struct BeamLinkHalf { BeamLinkHalf *next,*prev; BeamLink *owner; BeamProcess *process; };
struct BeamLink { BeamLinkHalf halves[2]; BeamAllocDomain *domain; int published; };
static void insert(BeamLinkHalf *h)
{
    BeamLinkHalf **head=&h->process->links;
    if(!*head) { h->next=h->prev=h; *head=h; }
    else { h->next=*head; h->prev=(*head)->prev; h->prev->next=h; (*head)->prev=h; }
}
static void erase(BeamLinkHalf *h)
{
    BeamLinkHalf **head=&h->process->links;
    if(h->next==h) { if(*head!=h) abort(); *head=NULL; }
    else { if(*head==h) *head=h->next; h->prev->next=h->next; h->next->prev=h->prev; }
    h->next=h->prev=NULL;
}
static BeamProcess *other(const BeamLinkHalf *half)
{ return half==&half->owner->halves[0]?half->owner->halves[1].process:half->owner->halves[0].process; }
BeamProcessStatus beam_link_prepare(BeamProcess *origin,BeamLink **out)
{
    *out=NULL; void *memory; BeamAllocDomain *domain=origin->entry_module->space->domain;
    if(beam_alloc_domain_allocate(domain,sizeof(BeamLink),&memory)!=BEAM_ALLOC_OK) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
    }
    BeamLink *link=memory; memset(link,0,sizeof(*link)); link->domain=domain;
    link->halves[0].owner=link->halves[1].owner=link; link->halves[0].process=origin;
    *out=link; return BEAM_PROCESS_READY;
}
void beam_link_discard(BeamLink *link)
{ if(link->published) abort(); beam_release(link->domain,link); }
void beam_link_publish(BeamLink *link,BeamProcess *target)
{
    BeamProcess *origin=link->halves[0].process;
    if(link->published || origin==target || !origin->identity.owner || !target->identity.owner ||
       origin->entry_module->space!=target->entry_module->space) abort();
    link->halves[1].process=target; insert(&link->halves[0]); insert(&link->halves[1]); link->published=1;
    beam_work_cross_effect(origin->work_active,target->work_birth);
}
static void detach(BeamLink *link)
{
    if(!link->published) abort();
    erase(&link->halves[0]); erase(&link->halves[1]); link->published=0; beam_link_discard(link);
}
static Eterm modify(BeamProcess *p,Eterm pid,int remove)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) goto work;
    if(!is_internal_pid(pid)) {
        if(is_external_pid(pid) || (pid&_TAG_IMMED1_MASK)==_TAG_IMMED1_PORT) p->status=BEAM_PROCESS_REFUSED;
        else p->freason=BEAM_EXC_BADARG;
        return THE_NON_VALUE;
    }
    BeamLinkHalf *first=p->links,*half=first;
    if(half) do {
        if(!beam_work_domain_charge(domain,1)) goto work;
        ++p->last_native_cost;
        if(other(half)->identity.id==pid) {
            if(remove) { beam_work_cross_effect(p->work_active,other(half)->work_birth); detach(half->owner); }
            return am_true;
        }
        half=half->next;
    } while(half!=first);
    if(remove || (p->identity.owner && p->identity.id==pid)) return am_true;
    BeamProcess *target=beam_pid_lookup(p->entry_module->space->pids,pid);
    if(!target || (target->status!=BEAM_PROCESS_READY && target->status!=BEAM_PROCESS_YIELDED)) {
        if(!(p->flags&F_TRAP_EXIT)) { p->freason=BEAM_EXC_NOPROC; return THE_NON_VALUE; }
        BeamProcessStatus status=beam_exit_signal_send(p,p,pid,am_noproc,BEAM_EXIT_LINK);
        if(status==BEAM_PROCESS_READY) return am_true;
        p->status=status; return THE_NON_VALUE;
    }
    Eterm self; BeamProcessStatus status=beam_process_identity(p,&self);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    BeamLink *link; status=beam_link_prepare(p,&link);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    beam_link_publish(link,target); return am_true;
work: p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
}
Eterm beam_bif_link_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return modify(p,args[0],0); }
Eterm beam_bif_unlink_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return modify(p,args[0],1); }
BeamProcessStatus beam_link_count(BeamProcess *caller,BeamProcess *target,size_t *out)
{
    *out=0; BeamLinkHalf *first=target->links,*half=first;
    if(half) do {
        if(!beam_work_domain_charge(caller->entry_module->space->domain,1)) return BEAM_PROCESS_WORK_LIMIT;
        ++caller->last_native_cost; ++*out; half=half->next;
    } while(half!=first);
    return BEAM_PROCESS_READY;
}
Eterm beam_link_list(BeamProcess *target,Eterm **hp)
{
    Eterm list=NIL; BeamLinkHalf *first=target->links,*half=first;
    if(half) do { list=CONS(*hp,other(half)->identity.id,list); *hp+=2; half=half->next; } while(half!=first);
    return list;
}
void beam_link_exit(BeamProcess *p,int notify)
{
    Eterm reason=am_normal; BeamProcessStatus status=BEAM_PROCESS_READY;
    if(notify && p->links) {
        if(p->status==BEAM_PROCESS_EXCEPTION && BEAM_GET_EXC_CLASS(p->freason)==BEAM_EXTAG_EXIT) reason=p->exception_value;
        else if(p->status==BEAM_PROCESS_EXCEPTION && BEAM_GET_EXC_CLASS(p->freason)==BEAM_EXTAG_ERROR) status=beam_error_down_reason(p,&reason);
        else if(p->status!=BEAM_PROCESS_DONE) status=p->status==BEAM_PROCESS_EXCEPTION?BEAM_PROCESS_REFUSED:p->status;
    }
    while(p->links) {
        BeamLink *link=p->links->owner; BeamProcess *target=other(p->links);
        if(notify) {
            if(status==BEAM_PROCESS_READY) status=beam_exit_signal_send(p,target,p->identity.id,reason,BEAM_EXIT_LINK);
            if(status!=BEAM_PROCESS_READY) {
                /* Infrastructure failure is never an EXIT message. Preserve its
                 * cause for the source and wake affected linked actors to fail. */
                BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
                if(cause==BEAM_ALLOC_WORK_LIMIT) status=BEAM_PROCESS_WORK_LIMIT;
                else if(cause==BEAM_ALLOC_LIMIT) status=BEAM_PROCESS_LIMIT;
                else if(cause==BEAM_ALLOC_NO_MEMORY) status=BEAM_PROCESS_NO_MEMORY;
                p->status=status;
                if(target->status==BEAM_PROCESS_READY || target->status==BEAM_PROCESS_YIELDED) { target->status=status; target->waiting=0; }
            }
        }
        detach(link);
    }
}
