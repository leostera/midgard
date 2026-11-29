/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1999-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BINARY_ERROR_H
#define LIBBEAM_CORE_BINARY_ERROR_H
#include "alloc.h"
#include "term.h"
typedef struct BeamProcess BeamProcess;
/* Native BSC_* descriptor identities; these are not execution permissions. */
typedef enum {
    BEAM_BSC_APPEND=0, BEAM_BSC_PRIVATE_APPEND=1, BEAM_BSC_BINARY=2,
    BEAM_BSC_BINARY_FIXED_SIZE=3, BEAM_BSC_BINARY_ALL=4, BEAM_BSC_FLOAT=5,
    BEAM_BSC_FLOAT_FIXED_SIZE=6, BEAM_BSC_INTEGER=7, BEAM_BSC_INTEGER_FIXED_SIZE=8,
    BEAM_BSC_STRING=9, BEAM_BSC_UTF8=10, BEAM_BSC_UTF16=11, BEAM_BSC_UTF32=12
} BeamBinarySegmentKind;
/* Construct the native #{cause => {Segment,Op,Info,Value},
 * function => format_bs_fail, module => erl_erts_errors} payload only.
 * No exception flags/reason, stacktrace, catch handling or opcode admission.
 * Info is an owned atom; Value belongs to the process or its retained literals.
 * Output is a stable C/control slot, not moving heap storage. Caller roots the
 * result before collection. Failure leaves output, heap and old roots unchanged;
 * success preserves heap credit and may move X/Y/exception roots. */
BeamAllocStatus beam_binary_error_payload(BeamProcess *,BeamBinarySegmentKind,Uint segment,
                                     Eterm info,Eterm value,Eterm *out);
/* Prepare native process error fields for construction failure. Only bare
 * BADARG/SYSTEM_LIMIT encoded reasons are accepted (see exception.h). Publish
 * payload then reason|EXF_HAS_EXT_INFO after all fallible work; failure preserves
 * both pending fields. Does not raise, build a trace or enter a catch handler. */
BeamAllocStatus beam_binary_error_prepare(BeamProcess *,BeamBinarySegmentKind,Uint segment,
                                     Uint reason,Eterm info,Eterm value);
#endif
