/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Payload construction from beam_emu.c:erts_prepare_bs_construct_fail_info.
 * Heap fragments become explicit fallible collection with a temporary root.
 */
#include "binary_error.h"
#include "flatmap.h"
#include "process_internal.h"
static Eterm operation(BeamBinarySegmentKind kind)
{
    switch(kind) {
    case BEAM_BSC_APPEND:case BEAM_BSC_PRIVATE_APPEND:case BEAM_BSC_BINARY:
    case BEAM_BSC_BINARY_FIXED_SIZE:case BEAM_BSC_BINARY_ALL:return am_binary;
    case BEAM_BSC_FLOAT:case BEAM_BSC_FLOAT_FIXED_SIZE:return am_float;
    case BEAM_BSC_INTEGER:case BEAM_BSC_INTEGER_FIXED_SIZE:return am_integer;
    case BEAM_BSC_STRING:return am_string;
    case BEAM_BSC_UTF8:return am_utf8;
    case BEAM_BSC_UTF16:return am_utf16;
    case BEAM_BSC_UTF32:return am_utf32;
    default:return am_none;
    }
}
BeamAllocStatus beam_binary_error_payload(BeamProcess *p,BeamBinarySegmentKind kind,Uint segment,
                                     Eterm info,Eterm value,Eterm *out)
{
    size_t need; Eterm *hp,cause,result;
    if(!p || !out || segment>(Uint)MAX_SMALL || !is_atom(info) ||
       atom_val(info)>=beam_atoms_count(p->entry_module->space->atoms)) return BEAM_ALLOC_INVALID;
    if(!beam_size_add(BEAM_MAP3_WORDS+5,p->heap_reserved,&need)) return BEAM_ALLOC_NO_MEMORY;
    if(p->construction_root!=NIL) abort();
    p->construction_root=value;
    if(!beam_heap_reserve(p,need,MAX_REG)) { p->construction_root=NIL; return BEAM_ALLOC_NO_MEMORY; }
    value=p->construction_root; p->construction_root=NIL;
    hp=p->htop;
    hp[0]=make_arityval(4); hp[1]=make_small(segment); hp[2]=operation(kind); hp[3]=info; hp[4]=value;
    cause=make_tuple(hp); hp+=5;
    /* Native MAP3 keys are already ordered by atom names, not local atom IDs. */
    result=beam_map3(hp,am_cause,cause,am_function,am_format_bs_fail,am_module,am_erl_erts_errors);
    p->htop=hp+BEAM_MAP3_WORDS; *out=result; return BEAM_ALLOC_OK;
}
BeamAllocStatus beam_binary_error_prepare(BeamProcess *p,BeamBinarySegmentKind kind,Uint segment,
                                     Uint reason,Eterm info,Eterm value)
{
    Eterm payload; BeamAllocStatus status;
    if(reason!=BEAM_EXC_BADARG && reason!=BEAM_EXC_SYSTEM_LIMIT) return BEAM_ALLOC_INVALID;
    status=beam_binary_error_payload(p,kind,segment,info,value,&payload);
    if(status!=BEAM_ALLOC_OK) return status;
    p->fvalue=payload; p->freason=reason|BEAM_EXF_HAS_EXT_INFO;
    return BEAM_ALLOC_OK;
}
