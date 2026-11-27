/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native bif.c raise_3 boundary with fallible owned trace preparation.
 */
#include "process_internal.h"
#include "raise_trace.h"
/* bif.c:exit_1 accepts any reason and raises an ordinary, catchable exit.
 * Resource failure takes precedence and must never become a guest exit. */
Eterm beam_bif_nif_error_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->fvalue=args[0]; p->freason=BEAM_EXC_ERROR; return THE_NON_VALUE;
}
Eterm beam_bif_exit_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->fvalue=args[0]; p->freason=BEAM_EXC_EXIT;
    return THE_NON_VALUE;
}
/* Native error_2 accepts any argument term. The wrapper is retained for trace
 * construction; only the first element becomes the terminal error reason. */
Eterm beam_bif_error_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(p->entry_module->space->domain,4)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=4; size_t need,before=p->collections;
    if(!beam_size_add(3,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_heap_reserve(p,need,2)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    p->fvalue=TUPLE2(p->htop,args[0],args[1]); p->htop+=3; p->freason=BEAM_EXC_ERROR_2;
    return THE_NON_VALUE;
}
Eterm beam_bif_raise_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    /* This allocating regular BIF receives the real X-register root array. */
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    Eterm trace;
    BeamRaiseTraceStatus status=beam_raise_trace_prepare(p,args[0],args[2],&trace);
    switch(status) {
    case BEAM_RAISE_TRACE_BADARG:return am_badarg;
    case BEAM_RAISE_TRACE_WORK_LIMIT:p->status=BEAM_PROCESS_WORK_LIMIT; break;
    case BEAM_RAISE_TRACE_MEMORY_LIMIT:p->status=BEAM_PROCESS_LIMIT; break;
    case BEAM_RAISE_TRACE_NO_MEMORY:p->status=BEAM_PROCESS_NO_MEMORY; break;
    case BEAM_RAISE_TRACE_INVALID:p->status=BEAM_PROCESS_INVALID; break;
    case BEAM_RAISE_TRACE_OK: {
        BeamRaisedTrace supplied;
        if(!beam_raise_trace_unpack(trace,&supplied)) abort();
        p->ftrace=trace; p->fvalue=args[1]; p->freason=supplied.reason;
        break;
    }
    }
    return THE_NON_VALUE;
}
