/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2017-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Local exit-signal semantics from erl_proc_sig_queue.c. Owned message fragments
 * replace foreign heap pointers; Engine serialization orders signal delivery.
 */
#include "exit_signal.h"
#include "process_internal.h"
BeamProcessStatus beam_exit_signal_send(BeamProcess *sender,BeamProcess *receiver,Eterm from,Eterm reason,BeamExitSignalKind kind)
{
    if(!sender || !receiver || sender->entry_module->space!=receiver->entry_module->space || !is_internal_pid(from))
        return BEAM_PROCESS_INVALID;
    if(kind!=BEAM_EXIT_EXPLICIT && kind!=BEAM_EXIT_LINK) return BEAM_PROCESS_INVALID;
    BeamAllocDomain *domain=sender->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return BEAM_PROCESS_WORK_LIMIT;
    ++sender->last_native_cost;
    /* A pending terminal signal is already ordered before this one. Neither a
     * later kill nor a trapped signal can rewrite that first exit reason. */
    if(receiver->exit_signal || (receiver->status!=BEAM_PROCESS_READY && receiver->status!=BEAM_PROCESS_YIELDED))
        return BEAM_PROCESS_READY;
    int kill=kind==BEAM_EXIT_EXPLICIT && reason==am_kill;
    int trap=(receiver->flags&F_TRAP_EXIT) && !kill;
    if(!trap && !kill && reason==am_normal && !(kind==BEAM_EXIT_EXPLICIT && sender==receiver))
        return BEAM_PROCESS_READY;
    Eterm tuple[4]={make_arityval(3),am_EXIT,from,reason};
    Eterm payload=trap?make_boxed(tuple):kill?am_killed:reason;
    BeamMessage *signal; Uint cost;
    BeamProcessStatus status=beam_message_create(sender->entry_module->space,payload,&signal,&cost);
    sender->last_native_cost+=cost;
    if(status!=BEAM_PROCESS_READY) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:status;
    }
    if(trap) {
        status=beam_message_deliver(receiver,signal);
        if(status!=BEAM_PROCESS_READY) beam_message_destroy(signal);
        return status;
    }
    beam_work_cross_effect(signal->budget,receiver->work_birth);
    receiver->exit_signal=signal; receiver->waiting=0;
    return BEAM_PROCESS_READY;
}
BeamProcessStatus beam_exit_signal_receive(BeamProcess *p)
{
    BeamMessage *signal=p->exit_signal;
    if(!signal) return BEAM_PROCESS_INVALID;
    /* Abandon an interrupted selective-receive candidate without consuming it.
     * The terminal path then belongs to the exit sender, not that candidate or
     * the receiver's original invocation. */
    beam_work_receive_end(p,0);
    if(!beam_work_receive_begin(p,signal)) return p->status;
    Eterm reason; BeamProcessStatus status=beam_message_import(p,signal,MAX_REG,&reason);
    beam_work_receive_end(p,1);
    if(status!=BEAM_PROCESS_READY) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        return cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:status;
    }
    p->freason=BEAM_EXC_EXIT; p->fvalue=p->exception_value=reason;
    p->exit_signal=NULL; beam_message_destroy(signal);
    return BEAM_PROCESS_EXCEPTION;
}
