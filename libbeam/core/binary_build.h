/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BINARY_BUILD_H
#define LIBBEAM_CORE_BINARY_BUILD_H
#include "binary_size.h"
#include "writable.h"
typedef enum {
    BEAM_BUILD_OK, BEAM_BUILD_GUEST_ERROR, BEAM_BUILD_INVALID, BEAM_BUILD_NO_MEMORY,
    BEAM_BUILD_LIMIT, BEAM_BUILD_REFUSED, BEAM_BUILD_ENVIRONMENT
} BeamBinaryBuildStatus;
typedef struct {
    BeamAllocDomain *domain; /* Stable scope, borrowed only within this instruction. */
    BeamBitWriter writer;
    Eterm result,float_info;
    size_t expected;
    Uint cost;
    BeamBinaryBuildStatus status;
    BeamBinaryFailure failure;
} BeamBinaryBuild;
/* One serialized, verified native instruction. No writer/temporary result may
 * survive collection: error preparation expires both and the caller must exit
 * the instruction. Success must finish exactly expected before publishing.
 * No callback or arbitrary source storage may retain an unrooted private alias.
 * These helpers confer no independent opcode admission. */
BeamBinaryBuildStatus beam_binary_build_begin(BeamProcess *,const Uint *,size_t count,size_t alloc,size_t live,BeamBinaryBuild *);
BeamBinaryBuildStatus beam_binary_build_raise(BeamProcess *,BeamBinaryBuild *);
BeamBinaryBuildStatus beam_binary_build_error(BeamProcess *,BeamBinaryBuild *,const Uint *descriptor,Uint reason,Eterm info,Eterm value);
int beam_build_binary_all(BeamBinaryBuild *,Eterm,unsigned);
int beam_build_binary(BeamBinaryBuild *,Eterm,size_t);
int beam_build_integer_be(BeamBinaryBuild *,Eterm,size_t);
int beam_build_integer_le(BeamBinaryBuild *,Eterm,size_t);
int beam_build_utf8(BeamBinaryBuild *,Eterm);
int beam_build_utf16(BeamBinaryBuild *,Eterm,Uint);
void beam_build_string(BeamBinaryBuild *,const unsigned char *,size_t);
Eterm beam_build_float(BeamBinaryBuild *,Eterm,size_t,Uint);
int beam_build_is_bitstring(Eterm);
#endif
