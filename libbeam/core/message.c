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
static LbProcessStatus publish(LbProcess *receiver,LbMessage *message)
{
    if(!receiver || !message || receiver->entry_module->space!=message->space) return LB_PROCESS_INVALID;
    LbProcessStatus status=lb_message_queue_append(&receiver->messages,message);
    if(status!=LB_PROCESS_READY) return status;
    if(receiver->hibernating) {
        receiver->hibernating=0;
        receiver->flags&=~(F_INSLPQUEUE|F_TIMO);
    }
    receiver->waiting=0;
    return LB_PROCESS_READY;
}
LbProcessStatus lb_message_deliver(LbProcess *receiver,LbMessage *message)
{
    LbProcessStatus status=publish(receiver,message);
    if(status==LB_PROCESS_READY) lb_work_cross_effect(message->budget,receiver->work_birth);
    return status;
}
/* The target world copies the data under a fresh budget of its own, as if
 * newly invoked; that family stays private to the receiver unless it messages
 * further. Any failure in the target drops the message, as delivery to a dead
 * process would: it never charges or fails the sender. Runs under the target's
 * world lock, on whichever thread holds it. */
void lb_message_deliver_bound(LbWorld *target,Eterm exposed,const unsigned char *bytes,size_t size)
{
    if(target->phase!=LB_WORLD_RUNNING) return;
    Uint lookup=0;
    LbProcess *receiver=lb_registry_lookup(target->space,exposed,&lookup);
    if(!receiver || receiver->messages.mq_len==INTPTR_MAX) return;
    LbAllocDomain *domain=&target->domain; LbMessage *message=NULL;
    lb_alloc_domain_begin_operation(domain);
    LbWorkBudget *budget=lb_work_budget_create_delivery(target);
    if(budget) {
        lb_work_domain_borrow(domain,budget);
        if(lb_message_create_external(target->space,bytes,size,budget,&message)==LB_PROCESS_READY &&
           publish(receiver,message)!=LB_PROCESS_READY) lb_message_destroy(message);
        lb_work_domain_borrow(domain,NULL);
        lb_work_domain_clear_failure(domain);
        lb_work_budget_release(budget);
    }
    lb_alloc_domain_begin_operation(domain);
}
/* The sender only reads the target's inbox: whether the name is registered
 * now, then a queued copy. The target may be running on another worker. */
static Eterm send_bound(LbProcess *sender,const LbWorldBinding *binding,Eterm term)
{
    Uint lookup=0;
    int registered=lb_world_inbox_registered(binding->target,binding->exposed,&lookup);
    if(!lb_work_domain_charge(sender->entry_module->space->domain,lookup)) {
        sender->status=LB_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    sender->last_native_cost+=lookup;
    /* A stopped or freed target, or no process under the exposed name, is an
     * unregistered name. */
    if(!registered) { sender->freason=LB_EXC_BADARG; return THE_NON_VALUE; }
    unsigned char *bytes; size_t size;
    LbProcessStatus status=lb_etf_encode_owned(sender,term,&bytes,&size);
    if(status==LB_PROCESS_EXCEPTION) { sender->freason=LB_EXC_BADARG; return THE_NON_VALUE; }
    if(status!=LB_PROCESS_READY) { sender->status=status; return THE_NON_VALUE; }
    /* The effect leaves this world; cancelling the sender cannot recall it. */
    lb_work_budget_escape(sender->work_active);
    lb_world_inbox_post(binding->target,binding->exposed,bytes,size);
    if(lb_alloc_domain_release(sender->entry_module->space->domain,bytes)!=LB_ALLOC_OK) abort();
    return term;
}
/* Selected native do_send local-PID branch: dead PIDs drop the message and
 * return it; live receivers own a self-contained copy before queue mutation.
 * Registered names resolve in the same namespace; missing names are badarg.
 * Ports/external destinations have no execution admission in this slice. */
Eterm lb_erl_send(LbProcess *sender,Eterm destination,Eterm term)
{
    sender->last_native_cost=1;
    LbCodeSpace *space=sender->entry_module->space; LbAlias *alias=NULL;
    if(!is_internal_pid(destination) && !is_atom(destination)) {
        if(lb_is_reference(destination)) {
            alias=lb_alias_lookup(space,destination,&sender->last_native_cost);
            if(!alias) { sender->freason=LB_EXC_BADARG; return THE_NON_VALUE; }
            if(!alias->active) return term;
        } else {
            if(is_pid(destination)) sender->status=LB_PROCESS_REFUSED;
            else sender->freason=LB_EXC_BADARG;
            return THE_NON_VALUE;
        }
    }
    if(!sender->world || !sender->running) { sender->status=LB_PROCESS_REFUSED; return THE_NON_VALUE; }
    if(is_atom(destination)) {
        const LbWorldBinding *binding=lb_world_binding_find(sender->world,destination,&sender->last_native_cost);
        if(binding) return send_bound(sender,binding,term);
    }
    LbProcess *receiver=alias?alias->owner:is_atom(destination)?lb_registry_lookup(space,destination,&sender->last_native_cost):lb_pid_lookup(space->pids,destination);
    if(lb_alloc_domain_failure(space->domain)==LB_ALLOC_WORK_LIMIT) {
        sender->status=LB_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    if(!receiver) {
        if(is_atom(destination)) { sender->freason=LB_EXC_BADARG; return THE_NON_VALUE; }
        return term;
    }
    if(receiver->messages.mq_len==INTPTR_MAX) { sender->status=LB_PROCESS_LIMIT; return THE_NON_VALUE; }
    Uint lookup_cost=sender->last_native_cost;
    Eterm from; LbProcessStatus status=lb_process_identity(sender,&from);
    if(status!=LB_PROCESS_READY) { sender->status=status; return THE_NON_VALUE; }
    Uint identity_cost=sender->last_native_cost,cost; LbMessage *message;
    status=lb_message_create(space,term,&message,&cost); sender->last_native_cost=lookup_cost+identity_cost+cost;
    if(status!=LB_PROCESS_READY) { sender->status=status; return THE_NON_VALUE; }
    message->m[2]=from; if(alias && alias->reply) message->reply_alias=alias;
    if(!lb_work_domain_charge(space->domain,1)) {
        lb_message_destroy(message); sender->status=LB_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    status=lb_message_deliver(receiver,message);
    if(status!=LB_PROCESS_READY) { lb_message_destroy(message); sender->status=status; return THE_NON_VALUE; }
    return term;
}
LbProcessStatus lb_message_import(LbProcess *receiver,const LbMessage *message,size_t live,Eterm *out)
{
    if(!out) return LB_PROCESS_INVALID;
    *out=THE_NON_VALUE;
    if(!receiver || !message || live>MAX_REG ||
       receiver->entry_module->space!=message->space) return LB_PROCESS_REFUSED;
    receiver->last_native_cost=1;
    size_t words=message->data.heap_frag?message->data.heap_frag->used_size:0,need;
    if(!lb_size_add(words,receiver->heap_reserved,&need) || need>LB_MAX_BINARY_BYTES/sizeof(Eterm)) return LB_PROCESS_LIMIT;
    if(!lb_work_domain_charge(receiver->entry_module->space->domain,words+lb_work_bulk_units(words))) return LB_PROCESS_WORK_LIMIT;
    size_t collections=receiver->collections;
    if(!lb_heap_reserve(receiver,need,live)) return LB_PROCESS_NO_MEMORY;
    if(receiver->collections!=collections) receiver->last_native_cost+=receiver->last_gc_cost;
    LbCodeSpace *space=message->space; LbFunLease *previous=receiver->fun_leases;
    LbAllocStatus held=lb_fun_retain_term(receiver,message->m[0],&receiver->last_native_cost);
    LbProcessStatus status=held==LB_ALLOC_NO_MEMORY?LB_PROCESS_NO_MEMORY:
        held==LB_ALLOC_WORK_LIMIT?LB_PROCESS_WORK_LIMIT:
        held==LB_ALLOC_LIMIT?LB_PROCESS_LIMIT:LB_PROCESS_REFUSED;
    if(held!=LB_ALLOC_OK) goto rollback_leases;
    Eterm *top=receiver->htop; LbOffHeap prepared={0};
    Eterm term=lb_copy_flat(message->m[0],&top,&prepared);
    status=LB_PROCESS_NO_MEMORY;
    if(is_non_value(term)) goto rollback_copy;
    if(top!=receiver->htop+words) abort();
    status=LB_PROCESS_LIMIT;
    if(prepared.overhead>UINT64_MAX-receiver->off_heap.overhead) goto rollback_copy;
    /* All fallible copying is complete. Chain ownership and the heap span
     * become visible together; no borrowed writer/temporary C alias survives. */
    if(prepared.first) {
        LbBinRef *tail=prepared.first;
        while(tail->next) { ++receiver->last_native_cost; tail=tail->next; }
        tail->next=receiver->off_heap.first; receiver->off_heap.first=prepared.first;
    }
    receiver->off_heap.overhead+=prepared.overhead;
    receiver->htop=top; receiver->last_native_cost+=words;
    *out=term; return LB_PROCESS_READY;
rollback_copy:
    lb_offheap_clear(&prepared);
rollback_leases:
    lb_fun_release_prefix(space,&receiver->fun_leases,previous); return status;
}
LbProcessStatus lb_message_peek_owned(LbProcess *receiver,Eterm *out)
{
    if(!receiver || !out) return LB_PROCESS_INVALID;
    *out=THE_NON_VALUE; receiver->last_native_cost=1;
    LbMessage *selected=*receiver->messages.save;
    if(!selected) {
        if(receiver->work_candidate) abort();
        receiver->receive_message=NULL; receiver->receive_root=NIL;
        return LB_PROCESS_READY;
    }
    if(!lb_work_receive_begin(receiver,selected)) return LB_PROCESS_LIMIT;
    if(!lb_work_domain_charge(selected->space->domain,1)) return LB_PROCESS_WORK_LIMIT;
    if(selected!=receiver->receive_message) {
        Eterm copied;
        receiver->receive_message=NULL; receiver->receive_root=NIL;
        LbProcessStatus status=lb_message_import(receiver,selected,0,&copied);
        if(status!=LB_PROCESS_READY) return status;
        receiver->receive_root=copied; receiver->receive_message=selected;
    }
    *out=receiver->receive_root; return LB_PROCESS_READY;
}
void lb_message_skip_owned(LbProcess *receiver)
{
    LbMessage *selected=*receiver->messages.save;
    if(!selected || selected!=receiver->receive_message) abort();
    receiver->receive_message=NULL; receiver->receive_root=NIL;
    receiver->messages.save=&selected->next;
    lb_work_receive_end(receiver,0);
}
void lb_message_consume_owned(LbProcess *receiver)
{
    LbMessage *selected=*receiver->messages.save;
    if(!selected || selected!=receiver->receive_message) abort();
    if(!lb_work_domain_charge(selected->space->domain,LB_RECV_MARKERS)) {
        receiver->status=LB_PROCESS_WORK_LIMIT; return;
    }
    if(selected->reply_alias) lb_alias_deactivate(selected->reply_alias);
    receiver->receive_message=NULL; receiver->receive_root=NIL;
    if(lb_message_queue_take(&receiver->messages)!=selected) abort();
    receiver->messages.save=&receiver->messages.first;
    lb_work_receive_end(receiver,1);
    lb_message_destroy(selected);
}
void lb_message_queue_init(LbMessageQueue *queue)
{
    queue->first=NULL; queue->last=queue->save=&queue->first; queue->mq_len=0; queue->markers=NULL;
}
LbProcessStatus lb_message_queue_append(LbMessageQueue *queue,LbMessage *message)
{
    if(!queue || !message || message->queue || message->next || !queue->last || *queue->last) return LB_PROCESS_INVALID;
    if(queue->mq_len==INTPTR_MAX) return LB_PROCESS_LIMIT;
    message->queue=queue;
    *queue->last=message; queue->last=&message->next; ++queue->mq_len;
    return LB_PROCESS_READY;
}
LbMessage *lb_message_queue_take(LbMessageQueue *queue)
{
    LbMessage *message=*queue->save;
    if(!message) return NULL;
    if(queue->mq_len<=0 || message->queue!=queue) abort();
    lb_receive_marker_unlink(queue,message,queue->save);
    *queue->save=message->next;
    if(queue->last==&message->next) queue->last=queue->save;
    message->next=NULL; message->queue=NULL; --queue->mq_len; return message;
}
void lb_message_queue_clear(LbMessageQueue *queue)
{
    queue->save=&queue->first;
    LbMessage *message;
    while((message=lb_message_queue_take(queue))) lb_message_destroy(message);
    LbRecvMarkerBlock *markers=queue->markers;
    lb_message_queue_init(queue); queue->markers=markers;
}

void lb_message_destroy(LbMessage *message)
{
    if(!message) return;
    if(message->queue) abort(); /* unlink and fix cursor/tail before freeing */
    LbCodeSpace *space=message->space;
    LbHeapFragment *fragment=message->data.heap_frag;
    if(fragment) {
        lb_offheap_clear(&fragment->off_heap);
        lb_release(space->domain,fragment);
    }
    lb_fun_release_roots(space,&message->leases);
    lb_work_budget_release(message->budget);
    if(!space->messages) abort(); --space->messages;
    lb_release(space->domain,message);
}
LbProcessStatus lb_message_create(LbCodeSpace *space,Eterm term,LbMessage **out,Uint *cost)
{
    if(!out || !cost || !space) return LB_PROCESS_INVALID;
    *out=NULL; *cost=0;
    if(space->loading) return LB_PROCESS_REFUSED;
    if(space->messages==SIZE_MAX) return LB_PROCESS_LIMIT;
    size_t words,bytes; void *memory;
    if(!lb_flat_size(space->domain,term,&words)) return LB_PROCESS_NO_MEMORY;
    *cost=1+words;
    if(words>LB_MAX_BINARY_BYTES/sizeof(Eterm) ||
       !lb_size_mul(words,sizeof(Eterm),&bytes) ||
       !lb_size_add(offsetof(LbHeapFragment,mem),bytes,&bytes)) return LB_PROCESS_LIMIT;
    if(lb_alloc_domain_allocate(space->domain,sizeof(LbMessage),&memory)!=LB_ALLOC_OK) return LB_PROCESS_NO_MEMORY;
    LbMessage *message=memory; memset(message,0,sizeof(*message)); message->space=space;
    message->m[0]=message->m[1]=message->m[2]=NIL;
    message->budget=lb_work_domain_owner(space->domain);
    if(lb_work_budget_retain(message->budget)!=LB_ALLOC_OK) {
        lb_release(space->domain,message); return LB_PROCESS_LIMIT;
    }
    /* Count only an internal prepared owner, never a mailbox publication.
     * The destructor rolls back every subsequently acquired prefix resource. */
    ++space->messages;
    LbAllocStatus held=lb_fun_retain_message_roots(space,&message->leases,term,cost);
    if(held!=LB_ALLOC_OK) {
        lb_message_destroy(message);
        return held==LB_ALLOC_NO_MEMORY?LB_PROCESS_NO_MEMORY:LB_PROCESS_REFUSED;
    }
    if(words) {
        if(!lb_work_domain_charge(space->domain,words+lb_work_bulk_units(words))) {
            lb_message_destroy(message); return LB_PROCESS_WORK_LIMIT;
        }
        if(lb_alloc_domain_allocate(space->domain,bytes,&memory)!=LB_ALLOC_OK) {
            lb_message_destroy(message); return LB_PROCESS_NO_MEMORY;
        }
        LbHeapFragment *fragment=memory;
        memset(fragment,0,offsetof(LbHeapFragment,mem)); fragment->alloc_size=words;
        message->data.heap_frag=fragment; Eterm *top=fragment->mem;
        Eterm copied=lb_copy_flat(term,&top,&fragment->off_heap);
        if(is_non_value(copied)) { lb_message_destroy(message); return LB_PROCESS_NO_MEMORY; }
        if(top!=fragment->mem+words) abort();
        fragment->used_size=words; message->m[0]=copied;
    } else message->m[0]=term;
    *out=message; return LB_PROCESS_READY;
}
