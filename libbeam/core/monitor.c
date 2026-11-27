/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2017-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * erl_monitor_link.h circular half lists, offset/container and owned ref data.
 * Only ordinary local process monitors; no aliases, distribution or tracing.
 */
#include "monitor.h"
#include "stacktrace.h"
#include "process_internal.h"
#define TARGET (UINT32_C(1)<<7)
#define IN_TABLE (UINT32_C(1)<<8)
static void insert(BeamMonitorNode **list,BeamMonitorNode *m)
{
    BeamMonitorNode *first=*list;
    if(m->flags&IN_TABLE) abort();
    if(!first) { m->node.list.next=m->node.list.prev=m; *list=m; }
    else {
        m->node.list.next=first; m->node.list.prev=first->node.list.prev;
        first->node.list.prev=m; m->node.list.prev->node.list.next=m;
    }
    m->flags|=IN_TABLE;
}
static void erase(BeamMonitorNode **list,BeamMonitorNode *m)
{
    if(!(m->flags&IN_TABLE)) abort();
    if(m->node.list.next==m) { if(*list!=m) abort(); *list=NULL; }
    else {
        if(*list==m) *list=m->node.list.next;
        m->node.list.prev->node.list.next=m->node.list.next;
        m->node.list.next->node.list.prev=m->node.list.prev;
    }
    m->flags&=~IN_TABLE;
}
static BeamMonitor *owner(BeamMonitorNode *node)
{ return (BeamMonitor *)((unsigned char *)node-node->offset); }
static int equal_ref(Eterm a,Eterm b)
{
    if(!is_boxed(a) || !is_boxed(b)) return 0;
    if(boxed_val(a)[0]!=BEAM_REF_HEADER || boxed_val(b)[0]!=BEAM_REF_HEADER) return 0;
    return !memcmp(boxed_val(a),boxed_val(b),BEAM_REF_WORDS*sizeof(Eterm));
}
BeamProcessStatus beam_monitor_prepare(BeamProcess *origin,Eterm ref,BeamMonitor **out)
{
    *out=NULL;
    if(!beam_reference(ref)) return BEAM_PROCESS_INVALID;
    void *memory;
    BeamAllocDomain *domain=origin->entry_module->space->domain;
    if(beam_alloc_domain_allocate(domain,sizeof(BeamMonitor),&memory)!=BEAM_ALLOC_OK) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
    }
    BeamMonitor *m=memory; memset(m,0,sizeof(*m));
    m->origin.offset=offsetof(BeamMonitor,origin); m->u.target.offset=offsetof(BeamMonitor,u.target);
    m->origin.key_offset=offsetof(BeamMonitor,ref)-offsetof(BeamMonitor,origin);
    m->u.target.key_offset=offsetof(BeamMonitor,ref)-offsetof(BeamMonitor,u.target);
    m->u.target.flags=TARGET; m->refc=0; m->origin_process=origin; m->target_name=NIL; m->down_tag=am_DOWN;
    memcpy(m->heap,boxed_val(ref),sizeof(m->heap)); m->ref=make_boxed(m->heap);
    *out=m; return BEAM_PROCESS_READY;
}
void beam_monitor_discard(BeamMonitor *m)
{
    if(!m) return;
    if(m->refc || (m->origin.flags&IN_TABLE) || (m->u.target.flags&IN_TABLE)) abort();
    if(beam_alloc_domain_release(m->origin_process->entry_module->space->domain,m)!=BEAM_ALLOC_OK) abort();
}
void beam_monitor_publish(BeamMonitor *m,BeamProcess *target)
{
    if(m->refc || !target->identity.owner || !m->origin_process->identity.owner ||
       (!is_nil(m->target_name) && !is_atom(m->target_name)) ||
       target->entry_module->space!=m->origin_process->entry_module->space) abort();
    beam_work_cross_effect(m->origin_process->work_active,target->work_birth);
    m->target_process=target; m->origin.other.item=target->identity.id;
    m->u.target.other.item=m->origin_process->identity.id;
    insert(&m->origin_process->monitors_origin,&m->origin);
    insert(&target->monitors_target,&m->u.target); m->refc=2;
}
static void detach(BeamMonitor *m)
{
    if(m->refc!=2) abort();
    erase(&m->origin_process->monitors_origin,&m->origin);
    erase(&m->target_process->monitors_target,&m->u.target); m->refc=0;
    beam_monitor_discard(m);
}
static int flush(BeamProcess *p,Eterm ref)
{
    int removed=0;
    BeamMessageQueue *q=&p->messages; BeamMessage **saved=q->save,**link=&q->first;
    while(*link) {
        BeamMessage *message=*link;
        BeamAllocDomain *domain=p->entry_module->space->domain;
        BeamWorkBudget *prior=beam_work_domain_owner(domain);
        beam_work_domain_borrow(domain,message->budget);
        int charged=beam_work_domain_charge(domain,1+BEAM_RECV_MARKERS);
        beam_work_domain_borrow(domain,prior);
        if(!charged) { p->status=BEAM_PROCESS_WORK_LIMIT; break; }
        Eterm value=message->m[0];
        if(is_tuple(value)) {
            Eterm *tuple=tuple_val(value);
            if(arityval(tuple[0])==5 && tuple[1]==am_DOWN && equal_ref(tuple[2],ref)) {
                if(saved==&message->next) saved=link;
                q->save=link;
                if(beam_message_queue_take(q)!=message) abort();
                beam_message_destroy(message); removed=1; continue;
            }
        }
        link=&message->next;
    }
    q->save=saved;
    return removed;
}
int beam_monitor_demonitor(BeamProcess *p,Eterm ref,int do_flush)
{
    int found=0,flushed=0;
    BeamMonitorNode *first=p->monitors_origin,*node=first;
    if(node) do {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
        BeamMonitor *m=owner(node); node=node->node.list.next;
        if(equal_ref(m->ref,ref)) { detach(m); found=1; break; }
    } while(node!=first);
    if(do_flush) flushed=flush(p,ref);
    return found && !flushed;
}
void beam_monitor_exit(BeamProcess *p,int notify)
{
    /* An exiting origin cannot receive DOWN and owns no surviving halves. */
    while(p->monitors_origin) detach(owner(p->monitors_origin));
    Eterm error_reason=THE_NON_VALUE; BeamProcessStatus captured=BEAM_PROCESS_READY;
    if(notify && p->monitors_target && p->status==BEAM_PROCESS_EXCEPTION && BEAM_GET_EXC_CLASS(p->freason)==BEAM_EXTAG_ERROR)
        captured=beam_error_down_reason(p,&error_reason);
    while(p->monitors_target) {
        BeamMonitor *m=owner(p->monitors_target); BeamProcess *origin=m->origin_process;
        if(notify) {
            BeamProcessStatus status=BEAM_PROCESS_READY;
            Eterm reason=am_normal;
            if(p->status==BEAM_PROCESS_EXCEPTION && BEAM_GET_EXC_CLASS(p->freason)==BEAM_EXTAG_EXIT)
                reason=p->exception_value;
            else if(p->status==BEAM_PROCESS_EXCEPTION && BEAM_GET_EXC_CLASS(p->freason)==BEAM_EXTAG_ERROR) {
                status=captured; reason=error_reason;
            } else if(p->status!=BEAM_PROCESS_DONE) status=p->status==BEAM_PROCESS_EXCEPTION?BEAM_PROCESS_REFUSED:p->status;
            if(status==BEAM_PROCESS_READY) {
                Eterm named[3]={make_arityval(2),m->target_name,p->entry_module->space->node_name};
                Eterm object=is_atom(m->target_name)?make_boxed(named):p->identity.id;
                Eterm tuple[6]={make_arityval(5),m->down_tag,m->ref,am_process,object,reason};
                BeamMessage *message; Uint cost;
                status=beam_message_create(p->entry_module->space,make_boxed(tuple),&message,&cost);
                if(status==BEAM_PROCESS_READY) {
                    beam_work_cross_effect(p->work_active,origin->work_birth);
                    status=beam_message_queue_append(&origin->messages,message);
                    if(status!=BEAM_PROCESS_READY) beam_message_destroy(message);
                }
            }
            if(status!=BEAM_PROCESS_READY) origin->status=status;
            origin->waiting=0;
        }
        detach(m);
    }
}
