/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Owned adaptation of native self-contained message heap fragments/copying.
 */
#include "message.h"
#include "receive_marker.h"
#include "process_internal.h"
#include "alias.h"
#include "registry.h"
#include "world_internal.h"

/* Publish an already-owned message at the serialized delivery boundary.
 * Caller accounts delivery work before entering; failed publication retains
 * caller ownership and cannot wake the receiver or escape a causal family. */
static BeamProcessStatus publish(BeamProcess *receiver,BeamMessage *message)
{
    if(!receiver || !message || receiver->entry_module->space!=message->space) return BEAM_PROCESS_INVALID;
    BeamProcessStatus status=beam_message_queue_append(&receiver->messages,message);
    if(status!=BEAM_PROCESS_READY) return status;
    if(receiver->hibernating) {
        receiver->hibernating=0;
        receiver->flags&=~(F_INSLPQUEUE|F_TIMO);
    }
    receiver->waiting=0;
    return BEAM_PROCESS_READY;
}
BeamProcessStatus beam_message_deliver(BeamProcess *receiver,BeamMessage *message)
{
    BeamProcessStatus status=publish(receiver,message);
    if(status==BEAM_PROCESS_READY) beam_work_cross_effect(message->budget,receiver->work_birth);
    return status;
}
/* The target world copies the data under a fresh budget of its own, as if
 * newly invoked; that family stays private to the receiver unless it messages
 * further. Any failure in the target drops the message, as delivery to a dead
 * process would: it never charges or fails the sender. Runs under the target's
 * world lock, on whichever thread holds it. */
void beam_message_deliver_bound(BeamWorld *target,Eterm exposed,const unsigned char *bytes,size_t size)
{
    if(target->phase!=BEAM_WORLD_RUNNING) return;
    Uint lookup=0;
    BeamProcess *receiver=beam_registry_lookup(target->space,exposed,&lookup);
    if(!receiver || receiver->messages.mq_len==INTPTR_MAX) return;
    BeamAllocDomain *domain=&target->domain; BeamMessage *message=NULL;
    beam_alloc_domain_begin_operation(domain);
    BeamWorkBudget *budget=beam_work_budget_create_delivery(target);
    if(budget) {
        beam_work_domain_borrow(domain,budget);
        if(beam_message_create_external(target->space,bytes,size,budget,&message)==BEAM_PROCESS_READY &&
           publish(receiver,message)!=BEAM_PROCESS_READY) beam_message_destroy(message);
        beam_work_domain_borrow(domain,NULL);
        beam_work_domain_clear_failure(domain);
        beam_work_budget_release(budget);
    }
    beam_alloc_domain_begin_operation(domain);
}
/* The sender only reads the target's inbox: whether the name is registered
 * now, then a queued copy. The target may be running on another worker. */
static Eterm send_bound(BeamProcess *sender,const BeamWorldBinding *binding,Eterm term)
{
    Uint lookup=0;
    int registered=beam_world_inbox_registered(binding->target,binding->exposed,&lookup);
    if(!beam_work_domain_charge(sender->entry_module->space->domain,lookup)) {
        sender->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    sender->last_native_cost+=lookup;
    /* A stopped or freed target, or no process under the exposed name, is an
     * unregistered name. */
    if(!registered) { sender->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    unsigned char *bytes; size_t size;
    BeamProcessStatus status=beam_etf_encode_owned(sender,term,&bytes,&size);
    if(status==BEAM_PROCESS_EXCEPTION) { sender->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(status!=BEAM_PROCESS_READY) { sender->status=status; return THE_NON_VALUE; }
    /* The effect leaves this world; cancelling the sender cannot recall it. */
    beam_work_budget_escape(sender->work_active);
    beam_world_inbox_post(binding->target,binding->exposed,bytes,size);
    if(beam_alloc_domain_release(sender->entry_module->space->domain,bytes)!=BEAM_ALLOC_OK) abort();
    return term;
}
/* Selected native do_send local-PID branch: dead PIDs drop the message and
 * return it; live receivers own a self-contained copy before queue mutation.
 * Registered names resolve in the same namespace; missing names are badarg.
 * Ports/external destinations have no execution admission in this slice. */
Eterm beam_erl_send(BeamProcess *sender,Eterm destination,Eterm term)
{
    sender->last_native_cost=1;
    BeamCodeSpace *space=sender->entry_module->space; BeamAlias *alias=NULL;
    if(!is_internal_pid(destination) && !is_atom(destination)) {
        if(beam_is_reference(destination)) {
            alias=beam_alias_lookup(space,destination,&sender->last_native_cost);
            if(!alias) { sender->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
            if(!alias->active) return term;
        } else {
            if(is_pid(destination)) sender->status=BEAM_PROCESS_REFUSED;
            else sender->freason=BEAM_EXC_BADARG;
            return THE_NON_VALUE;
        }
    }
    if(!sender->world || !sender->running) { sender->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    if(is_atom(destination)) {
        const BeamWorldBinding *binding=beam_world_binding_find(sender->world,destination,&sender->last_native_cost);
        if(binding) return send_bound(sender,binding,term);
    }
    BeamProcess *receiver=alias?alias->owner:is_atom(destination)?beam_registry_lookup(space,destination,&sender->last_native_cost):beam_pid_lookup(space->pids,destination);
    if(beam_alloc_domain_failure(space->domain)==BEAM_ALLOC_WORK_LIMIT) {
        sender->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    if(!receiver) {
        if(is_atom(destination)) { sender->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        return term;
    }
    if(receiver->messages.mq_len==INTPTR_MAX) { sender->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    Uint lookup_cost=sender->last_native_cost;
    Eterm from; BeamProcessStatus status=beam_process_identity(sender,&from);
    if(status!=BEAM_PROCESS_READY) { sender->status=status; return THE_NON_VALUE; }
    Uint identity_cost=sender->last_native_cost,cost; BeamMessage *message;
    status=beam_message_create(space,term,&message,&cost); sender->last_native_cost=lookup_cost+identity_cost+cost;
    if(status!=BEAM_PROCESS_READY) { sender->status=status; return THE_NON_VALUE; }
    message->m[2]=from; if(alias && alias->reply) message->reply_alias=alias;
    if(!beam_work_domain_charge(space->domain,1)) {
        beam_message_destroy(message); sender->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    status=beam_message_deliver(receiver,message);
    if(status!=BEAM_PROCESS_READY) { beam_message_destroy(message); sender->status=status; return THE_NON_VALUE; }
    return term;
}
BeamProcessStatus beam_message_import(BeamProcess *receiver,const BeamMessage *message,size_t live,Eterm *out)
{
    if(!out) return BEAM_PROCESS_INVALID;
    *out=THE_NON_VALUE;
    if(!receiver || !message || live>MAX_REG ||
       receiver->entry_module->space!=message->space) return BEAM_PROCESS_REFUSED;
    receiver->last_native_cost=1;
    size_t words=message->data.heap_frag?message->data.heap_frag->used_size:0,need;
    if(!beam_size_add(words,receiver->heap_reserved,&need) || need>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) return BEAM_PROCESS_LIMIT;
    if(!beam_work_domain_charge(receiver->entry_module->space->domain,words+beam_work_bulk_units(words))) return BEAM_PROCESS_WORK_LIMIT;
    size_t collections=receiver->collections;
    if(!beam_heap_reserve(receiver,need,live)) return BEAM_PROCESS_NO_MEMORY;
    if(receiver->collections!=collections) receiver->last_native_cost+=receiver->last_gc_cost;
    BeamCodeSpace *space=message->space; BeamFunLease *previous=receiver->fun_leases;
    BeamAllocStatus held=beam_fun_retain_term(receiver,message->m[0],&receiver->last_native_cost);
    BeamProcessStatus status=held==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:
        held==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
        held==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_REFUSED;
    if(held!=BEAM_ALLOC_OK) goto rollback_leases;
    Eterm *top=receiver->htop; BeamOffHeap prepared={0};
    Eterm term=beam_copy_flat(message->m[0],&top,&prepared);
    status=BEAM_PROCESS_NO_MEMORY;
    if(is_non_value(term)) goto rollback_copy;
    if(top!=receiver->htop+words) abort();
    status=BEAM_PROCESS_LIMIT;
    if(prepared.overhead>UINT64_MAX-receiver->off_heap.overhead) goto rollback_copy;
    /* All fallible copying is complete. Chain ownership and the heap span
     * become visible together; no borrowed writer/temporary C alias survives. */
    if(prepared.first) {
        BeamBinRef *tail=prepared.first;
        while(tail->next) { ++receiver->last_native_cost; tail=tail->next; }
        tail->next=receiver->off_heap.first; receiver->off_heap.first=prepared.first;
    }
    receiver->off_heap.overhead+=prepared.overhead;
    receiver->htop=top; receiver->last_native_cost+=words;
    *out=term; return BEAM_PROCESS_READY;
rollback_copy:
    beam_offheap_clear(&prepared);
rollback_leases:
    beam_fun_release_prefix(space,&receiver->fun_leases,previous); return status;
}
BeamProcessStatus beam_message_peek_owned(BeamProcess *receiver,Eterm *out)
{
    if(!receiver || !out) return BEAM_PROCESS_INVALID;
    *out=THE_NON_VALUE; receiver->last_native_cost=1;
    BeamMessage *selected=*receiver->messages.save;
    if(!selected) {
        if(receiver->work_candidate) abort();
        receiver->receive_message=NULL; receiver->receive_root=NIL;
        return BEAM_PROCESS_READY;
    }
    if(!beam_work_receive_begin(receiver,selected)) return BEAM_PROCESS_LIMIT;
    if(!beam_work_domain_charge(selected->space->domain,1)) return BEAM_PROCESS_WORK_LIMIT;
    if(selected!=receiver->receive_message) {
        Eterm copied;
        receiver->receive_message=NULL; receiver->receive_root=NIL;
        BeamProcessStatus status=beam_message_import(receiver,selected,0,&copied);
        if(status!=BEAM_PROCESS_READY) return status;
        receiver->receive_root=copied; receiver->receive_message=selected;
    }
    *out=receiver->receive_root; return BEAM_PROCESS_READY;
}
void beam_message_skip_owned(BeamProcess *receiver)
{
    BeamMessage *selected=*receiver->messages.save;
    if(!selected || selected!=receiver->receive_message) abort();
    receiver->receive_message=NULL; receiver->receive_root=NIL;
    receiver->messages.save=&selected->next;
    beam_work_receive_end(receiver,0);
}
void beam_message_consume_owned(BeamProcess *receiver)
{
    BeamMessage *selected=*receiver->messages.save;
    if(!selected || selected!=receiver->receive_message) abort();
    if(!beam_work_domain_charge(selected->space->domain,BEAM_RECV_MARKERS)) {
        receiver->status=BEAM_PROCESS_WORK_LIMIT; return;
    }
    if(selected->reply_alias) beam_alias_deactivate(selected->reply_alias);
    receiver->receive_message=NULL; receiver->receive_root=NIL;
    if(beam_message_queue_take(&receiver->messages)!=selected) abort();
    receiver->messages.save=&receiver->messages.first;
    beam_work_receive_end(receiver,1);
    beam_message_destroy(selected);
}
void beam_message_queue_init(BeamMessageQueue *queue)
{
    queue->first=NULL; queue->last=queue->save=&queue->first; queue->mq_len=0; queue->markers=NULL;
}
BeamProcessStatus beam_message_queue_append(BeamMessageQueue *queue,BeamMessage *message)
{
    if(!queue || !message || message->queue || message->next || !queue->last || *queue->last) return BEAM_PROCESS_INVALID;
    if(queue->mq_len==INTPTR_MAX) return BEAM_PROCESS_LIMIT;
    message->queue=queue;
    *queue->last=message; queue->last=&message->next; ++queue->mq_len;
    return BEAM_PROCESS_READY;
}
BeamMessage *beam_message_queue_take(BeamMessageQueue *queue)
{
    BeamMessage *message=*queue->save;
    if(!message) return NULL;
    if(queue->mq_len<=0 || message->queue!=queue) abort();
    beam_receive_marker_unlink(queue,message,queue->save);
    *queue->save=message->next;
    if(queue->last==&message->next) queue->last=queue->save;
    message->next=NULL; message->queue=NULL; --queue->mq_len; return message;
}
void beam_message_queue_clear(BeamMessageQueue *queue)
{
    queue->save=&queue->first;
    BeamMessage *message;
    while((message=beam_message_queue_take(queue))) beam_message_destroy(message);
    BeamRecvMarkerBlock *markers=queue->markers;
    beam_message_queue_init(queue); queue->markers=markers;
}

void beam_message_destroy(BeamMessage *message)
{
    if(!message) return;
    if(message->queue) abort(); /* unlink and fix cursor/tail before freeing */
    BeamCodeSpace *space=message->space;
    BeamHeapFragment *fragment=message->data.heap_frag;
    if(fragment) {
        beam_offheap_clear(&fragment->off_heap);
        beam_release(space->domain,fragment);
    }
    beam_fun_release_roots(space,&message->leases);
    beam_work_budget_release(message->budget);
    if(!space->messages) abort(); --space->messages;
    beam_release(space->domain,message);
}
BeamProcessStatus beam_message_create(BeamCodeSpace *space,Eterm term,BeamMessage **out,Uint *cost)
{
    if(!out || !cost || !space) return BEAM_PROCESS_INVALID;
    *out=NULL; *cost=0;
    if(space->loading) return BEAM_PROCESS_REFUSED;
    if(space->messages==SIZE_MAX) return BEAM_PROCESS_LIMIT;
    size_t words,bytes; void *memory;
    if(!beam_flat_size(space->domain,term,&words)) return BEAM_PROCESS_NO_MEMORY;
    *cost=1+words;
    if(words>BEAM_MAX_BINARY_BYTES/sizeof(Eterm) ||
       !beam_size_mul(words,sizeof(Eterm),&bytes) ||
       !beam_size_add(offsetof(BeamHeapFragment,mem),bytes,&bytes)) return BEAM_PROCESS_LIMIT;
    if(beam_alloc_domain_allocate(space->domain,sizeof(BeamMessage),&memory)!=BEAM_ALLOC_OK) return BEAM_PROCESS_NO_MEMORY;
    BeamMessage *message=memory; memset(message,0,sizeof(*message)); message->space=space;
    message->m[0]=message->m[1]=message->m[2]=NIL;
    message->budget=beam_work_domain_owner(space->domain);
    if(beam_work_budget_retain(message->budget)!=BEAM_ALLOC_OK) {
        beam_release(space->domain,message); return BEAM_PROCESS_LIMIT;
    }
    /* Count only an internal prepared owner, never a mailbox publication.
     * The destructor rolls back every subsequently acquired prefix resource. */
    ++space->messages;
    BeamAllocStatus held=beam_fun_retain_message_roots(space,&message->leases,term,cost);
    if(held!=BEAM_ALLOC_OK) {
        beam_message_destroy(message);
        return held==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_REFUSED;
    }
    if(words) {
        if(!beam_work_domain_charge(space->domain,words+beam_work_bulk_units(words))) {
            beam_message_destroy(message); return BEAM_PROCESS_WORK_LIMIT;
        }
        if(beam_alloc_domain_allocate(space->domain,bytes,&memory)!=BEAM_ALLOC_OK) {
            beam_message_destroy(message); return BEAM_PROCESS_NO_MEMORY;
        }
        BeamHeapFragment *fragment=memory;
        memset(fragment,0,offsetof(BeamHeapFragment,mem)); fragment->alloc_size=words;
        message->data.heap_frag=fragment; Eterm *top=fragment->mem;
        Eterm copied=beam_copy_flat(term,&top,&fragment->off_heap);
        if(is_non_value(copied)) { beam_message_destroy(message); return BEAM_PROCESS_NO_MEMORY; }
        if(top!=fragment->mem+words) abort();
        fragment->used_size=words; message->m[0]=copied;
    } else message->m[0]=term;
    *out=message; return BEAM_PROCESS_READY;
}
