/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native local-fun layouts from erl_fun.h and erl_term.h.
 */
#ifndef LIBBEAM_CORE_FUN_H
#define LIBBEAM_CORE_FUN_H
#include "code_internal.h"
#define BEAM_FUN_ARITY_SHIFT 8u
#define BEAM_FUN_ENV_SHIFT 16u
#define BEAM_FUN_KIND_SHIFT 24u
#define BEAM_FUN_WORDS 2u
#define BEAM_FUN_HEADER(arity,free) (FUN_SUBTAG|((Uint)(arity)<<BEAM_FUN_ARITY_SHIFT)|((Uint)(free)<<BEAM_FUN_ENV_SHIFT))
typedef struct BeamFunEntry {
    BeamDispatchable dispatch;
    const BeamInstr *pend_purge_address;
    Eterm module;
    unsigned char uniq[16];
    int arity,index,old_uniq,old_index;
    /* Owned sidecar after the native entry prefix. */
    BeamCodeModule *owner;
    Eterm function;
} BeamFunEntry;
typedef struct {
    Eterm thing_word;
    union { const BeamFunEntry *fun; const Export *exp; } entry;
    Eterm env[];
} BeamFun;
_Static_assert(sizeof(BeamFun)==BEAM_FUN_WORDS*sizeof(Eterm),"native fun prefix");
_Static_assert(offsetof(BeamFunEntry,owner)==9*sizeof(Eterm),"native local entry prefix before owner sidecar");
static inline size_t beam_fun_free(const BeamFun *fun) { return (fun->thing_word>>BEAM_FUN_ENV_SHIFT)&255u; }
static inline unsigned beam_fun_arity(const BeamFun *fun) { return (unsigned)((fun->thing_word>>BEAM_FUN_ARITY_SHIFT)&255u); }
static inline int beam_fun_is_external(const BeamFun *fun) { return (int)(fun->thing_word>>BEAM_FUN_KIND_SHIFT); }
/* External funs have no environment; their export is resolved before code
 * publication. Local fun entries must already belong to the owning code space. */
static inline const BeamFun *beam_fun(Eterm value)
{
    if(!is_boxed(value) || (*boxed_val(value)&_TAG_HEADER_MASK)!=FUN_SUBTAG) return NULL;
    const BeamFun *fun=(const BeamFun *)boxed_val(value);
    if((fun->thing_word&0xc0u) || beam_fun_is_external(fun)>1 ||
       (beam_fun_is_external(fun) ? beam_fun_free(fun)!=0 : !fun->entry.fun)) abort();
    return fun;
}
typedef struct BeamFunLease {
    struct BeamFunLease *next;
    const BeamFunEntry *entry;
    BeamCodeModule *owner;
    int marked;
} BeamFunLease;
/* Retain before publishing a fun or copying one into the process; no borrowed
 * entry survives module retirement. The fallible step does not move the heap. */
BeamAllocStatus beam_fun_retain(BeamProcess *,const BeamFunEntry *);
BeamAllocStatus beam_fun_retain_export(BeamCodeSpace *,BeamFunLease **,const Export *,Uint *cost);
void beam_fun_mark_export(BeamProcess *,const Export *);
/* Valid owned terms only. Prepare all embedded defining modules before copy.
 * A failure may leave additional destination leases; destroy the unpublished
 * destination to roll back. cost is incremented by actual visited terms. */
BeamAllocStatus beam_fun_retain_term(BeamProcess *,Eterm,Uint *cost);
/* Independent term owners (native message fragments) retain code without a
 * fake process or a second runtime graph. Failure leaves owned prefix leases
 * for exact rollback through release_roots. */
BeamAllocStatus beam_fun_retain_roots(BeamCodeSpace *,BeamFunLease **,Eterm,Uint *cost);
/* Same owned term walk, pinning nested writable backing before message copy. */
BeamAllocStatus beam_fun_retain_message_roots(BeamCodeSpace *,BeamFunLease **,Eterm,Uint *cost);
void beam_fun_release_roots(BeamCodeSpace *,BeamFunLease **);
void beam_fun_release_prefix(BeamCodeSpace *,BeamFunLease **,BeamFunLease *stop);
void beam_fun_leases_clear(BeamProcess *);
/* Infallible GC commit: reset marks, mark each copied live fun, sweep afterward.
 * Every live entry must already have a lease. Missing leases are invariants. */
void beam_fun_marks_clear(BeamProcess *);
void beam_fun_mark(BeamProcess *,const BeamFunEntry *);
Uint beam_fun_mark_code(BeamProcess *); /* in-flight PC and saved continuations */
void beam_fun_sweep(BeamProcess *);
const BeamInstr *beam_fun_call(BeamProcess *,unsigned arity);
BeamAllocStatus beam_fun_prepare_instruction(BeamProcess *,const BeamInstr *,Uint *cost);
int beam_fun_is_arity(Eterm,Uint);
Eterm beam_fun_test_arity(BeamProcess *,Eterm,Eterm);
Eterm beam_bif_fun_info_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_fun_info_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_fun_info_mfa_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_fun_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_make_fun_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_function_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_function_2(BeamProcess *,Eterm *,const BeamInstr *);
#endif
