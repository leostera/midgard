/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1997-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Selected erl_bits.h matching context representation.
 */
#ifndef LIBBEAM_CORE_BINARY_MATCH_H
#define LIBBEAM_CORE_BINARY_MATCH_H
#include "binary.h"
#include "beam_process.h"
/* Native MATCH_CONTEXT is mutable without VOLATILE; writers use both bits. */
static inline int beam_is_match_context(const BeamSubBits *sub)
{ return (sub->base_flags&BEAM_SUB_WRITABLE)==BEAM_SUB_MUTABLE; }
BeamSubBits *beam_bs_start_match(BeamProcess *,Eterm);
/* Compare an admitted, code-owned literal with the current match cursor.
 * Return 1 on match (and advance), 0 on mismatch (leave cursor unchanged),
 * -1 on an invalid cursor. The caller charges bounded work before comparing. */
int beam_bs_match_string(BeamSubBits *,const unsigned char *literal,size_t bits);
#endif
