/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_TERM_COMPARE_H
#define LIBBEAM_CORE_TERM_COMPARE_H
#include "binary.h"
/* Valid owned terms from ONE namespace; not a validator for hostile raw words.
 * No GC/yield/mutation. Scratch allocation is fallible and always released.
 * On allocation refusal, equal is untouched; failure is never inequality. */
BeamAllocStatus beam_term_equal(BeamAllocDomain *,Eterm a,Eterm b,int *equal);
/* Erlang ==: exact structural equality except numeric integer/float coercion. */
BeamAllocStatus beam_term_loose_equal(BeamAllocDomain *,Eterm a,Eterm b,int *equal);
/* Valid borrowed views. Native bit comparison, including unaligned tails. */
int beam_bitstrings_equal(BeamBitstringView a,BeamBitstringView b);
int beam_bitstrings_compare(BeamBitstringView a,BeamBitstringView b);
#endif
