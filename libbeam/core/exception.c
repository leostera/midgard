/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native beam_common.c error/class tables and expand_error_value.
 */
#include "exception.h"
#include "process_internal.h"
static const Eterm error_atom[BEAM_NUMBER_EXIT_CODES]={
    am_internal_error,am_normal,am_internal_error,am_badarg,am_badarith,
    am_badmatch,am_function_clause,am_case_clause,am_if_clause,am_undef,
    am_badfun,am_badarity,am_timeout_value,am_noproc,am_notalive,
    am_system_limit,am_try_clause,am_notsup,am_badmap,am_badkey,
    am_badrecord,am_badfield,am_novalue
};
static const Eterm exception_tag[BEAM_NUMBER_EXC_TAGS]={am_error,am_exit,am_throw};
int beam_exception_code_valid(Uint code)
{
    return code!=BEAM_EXC_NULL && code!=BEAM_TRAP &&
        !(code&~(Uint)(BEAM_EXC_CLASSBITS|BEAM_EXC_FLAGBITS|BEAM_EXC_INDEXBITS)) &&
        BEAM_GET_EXC_CLASS(code)<BEAM_NUMBER_EXC_TAGS && BEAM_GET_EXC_INDEX(code)<BEAM_NUMBER_EXIT_CODES;
}
Eterm beam_exception_atom(Uint code)
{
    if(!beam_exception_code_valid(code) || !BEAM_GET_EXC_INDEX(code)) return THE_NON_VALUE;
    return error_atom[BEAM_GET_EXC_INDEX(code)];
}
Eterm beam_exception_class(Uint code)
{
    return beam_exception_code_valid(code)?exception_tag[BEAM_GET_EXC_CLASS(code)]:THE_NON_VALUE;
}
BeamAllocStatus beam_exception_expand(BeamProcess *p,Uint code,Eterm value,Eterm *out)
{
    size_t index,need; Eterm result;
    if(!p || !out || !beam_exception_code_valid(code) || is_non_value(value) ||
       (code&BEAM_EXF_PANIC) || BEAM_GET_EXC_INDEX(code)==2) return BEAM_ALLOC_INVALID;
    index=BEAM_GET_EXC_INDEX(code);
    switch(index) {
    case BEAM_GET_EXC_INDEX(BEAM_EXC_PRIMARY):result=value;break;
    case BEAM_GET_EXC_INDEX(BEAM_EXC_BADMATCH):case BEAM_GET_EXC_INDEX(BEAM_EXC_CASE_CLAUSE):
    case BEAM_GET_EXC_INDEX(BEAM_EXC_TRY_CLAUSE):case BEAM_GET_EXC_INDEX(BEAM_EXC_BADFUN):
    case BEAM_GET_EXC_INDEX(BEAM_EXC_BADARITY):case BEAM_GET_EXC_INDEX(BEAM_EXC_BADMAP):
    case BEAM_GET_EXC_INDEX(BEAM_EXC_BADKEY):case BEAM_GET_EXC_INDEX(BEAM_EXC_BADRECORD):
    case BEAM_GET_EXC_INDEX(BEAM_EXC_BADFIELD):case BEAM_GET_EXC_INDEX(BEAM_EXC_NOVALUE):
        if(!beam_size_add(3,p->heap_reserved,&need)) return BEAM_ALLOC_NO_MEMORY;
        if(p->construction_root!=NIL) abort();
        p->construction_root=value;
        if(!beam_heap_reserve(p,need,MAX_REG)) { p->construction_root=NIL; return BEAM_ALLOC_NO_MEMORY; }
        value=p->construction_root; p->construction_root=NIL;
        result=TUPLE2(p->htop,error_atom[index],value); p->htop+=3; break;
    default:result=error_atom[index];break;
    }
    *out=result; return BEAM_ALLOC_OK;
}
