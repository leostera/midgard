/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * binary.c:integer_to_binary/1 with explicit process-owned continuation,
 * fallible scratch and the existing owned binary constructor.
 */
#include "process_internal.h"
#include "big.h"
#define DECIMAL_SLICE_WORDS 4096
static Eterm no_memory(BeamProcess *p)
{
    p->status=BEAM_PROCESS_NO_MEMORY; return THE_NON_VALUE;
}
static Eterm publish(BeamProcess *p,BeamDecimalView view)
{
    size_t words=beam_bitstring_heap_words(view.size*8),need,collections=p->collections;
    Eterm result; BeamAllocDomain *domain=p->entry_module->space->domain;
    /* The view borrows a stack buffer or independent owned scratch, never the
     * process heap. It therefore survives this possible copying collection. */
    if(!words || !beam_size_add(words,p->heap_reserved,&need) || !beam_heap_reserve(p,need,MAX_REG)) return no_memory(p);
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    if(beam_bitstring_build(domain,&p->off_heap,&p->htop,view.data,view.size*8,0,&result)!=BEAM_ALLOC_OK) return no_memory(p);
    return result;
}
Eterm beam_bif_integer_to_binary_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; size_t work; Eterm result;
    (void)pc; p->last_native_cost=0;
    if(!p->decimal) {
        BeamAllocStatus status;
        if(is_small(args[0])) {
            unsigned char output[BEAM_DECIMAL_SMALL_BYTES];
            if(!beam_work_domain_charge(domain,BEAM_DECIMAL_SMALL_BYTES)) return no_memory(p);
            return publish(p,beam_decimal_small(signed_val(args[0]),output));
        }
        if(!beam_is_big(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        status=beam_decimal_create(domain,args[0],&p->decimal);
        if(status==BEAM_ALLOC_NO_MEMORY) return no_memory(p);
        if(status!=BEAM_ALLOC_OK) { p->freason=BEAM_EXC_SYSTEM_LIMIT; return THE_NON_VALUE; }
    }
    if(!beam_decimal_step(p->decimal,DECIMAL_SLICE_WORDS,&work)) {
        p->last_native_cost=work/16+1;
        return THE_NON_VALUE; /* owned continuation, not a guest exception */
    }
    p->last_native_cost=work/16+1;
    result=publish(p,beam_decimal_view(p->decimal));
    beam_decimal_destroy(p->decimal); p->decimal=NULL; return result;
}
