/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1997-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * erl_bits.c erts_bs_start_match_3 and erl_sub_bits_init, owned heap boundary.
 */
#include "process_internal.h"
#include "binary_match.h"
#include <string.h>
BeamSubBits *beam_bs_start_match(BeamProcess *p,Eterm value)
{
    /* Whole native start-match dispatch reserves and reloads before entry.
     * Pinning is infallible: revoke a writable backing before borrowing base. */
    if(!beam_bitstring_pin(value)) abort();
    BeamBitstringView view;
    if(!beam_bitstring_view(value,&view)) abort();
    Eterm orig=value;
    if(*boxed_val(value)==BEAM_HEADER_SUB_BITS) orig=((BeamSubBits *)boxed_val(value))->orig;
    BeamSubBits *sub=(BeamSubBits *)p->htop; p->htop+=BEAM_SUB_BITS_WORDS;
    sub->thing_word=BEAM_HEADER_SUB_BITS;
    sub->base_flags=(Uint)view.data|BEAM_SUB_MUTABLE;
    sub->start=view.bit_offset; sub->end=view.bit_offset+view.bit_size;
    sub->orig=orig;
    return sub;
}

int beam_bs_match_string(BeamSubBits *sub,const unsigned char *literal,size_t bits)
{
    if(!sub || !beam_is_match_context(sub) || sub->start>sub->end ||
       (bits && !literal)) return -1;
    if(bits>sub->end-sub->start) return 0;
    const unsigned char *base=(const unsigned char *)(sub->base_flags&~(Uint)BEAM_SUB_WRITABLE);
    size_t offset=sub->start,whole=bits/8,tail=bits&7;
    if(!base) return -1;
    if(!(offset&7)) {
        const unsigned char *actual=base+offset/8;
        if(whole && memcmp(actual,literal,whole)) return 0;
        if(tail && ((actual[whole]^literal[whole])&(0xffu<<(8-tail)))) return 0;
    } else {
        size_t byte=offset/8,shift=offset&7;
        for(size_t i=0;i<whole;++i) {
            unsigned actual=(unsigned)base[byte+i]<<shift | base[byte+i+1]>>(8-shift);
            if((unsigned char)actual!=literal[i]) return 0;
        }
        if(tail) {
            unsigned actual=(unsigned)base[byte+whole]<<shift;
            if(shift+tail>8) actual|=base[byte+whole+1]>>(8-shift);
            if(((actual^literal[whole])&(0xffu<<(8-tail)))) return 0;
        }
    }
    sub->start+=bits;
    return 1;
}
