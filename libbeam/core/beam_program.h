/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2020-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BEAM_PROGRAM_H
#define LIBBEAM_CORE_BEAM_PROGRAM_H
#include "atoms.h"
#include "opcodes.h"
/* BeamOp/BeamOpArg shapes from beam_file.h. Generic operations are loader IR,
 * never an alternate executable bytecode format. All views borrow the program. */
typedef struct { int type; Sint val; } BeamBeamArg;
typedef struct BeamBeamOp {
    struct BeamBeamOp *next;
    unsigned op, arity;
    size_t offset;
    BeamBeamArg *a;
    BeamBeamArg def_args[8];
} BeamBeamOp;
typedef struct BeamBeamProgram BeamBeamProgram;
typedef struct { Eterm function; uint32_t arity, label, index, num_free, old_uniq; } BeamBeamLambda;
typedef struct { uint16_t types, flags, unit; int64_t min, max; } BeamBeamType;
typedef struct { BeamBeamStatus status; size_t offset; const char *stage; } BeamBeamError;
/* Copies input; all parsing/term construction precedes a SINGLE atomic atom
 * admission. Failure leaves namespace contents/backing unchanged. Serialized;
 * domain/table live until destroy. Bounded 64 MiB preparation arena, not quota.
 * This does NOT transform/emit/link/publish executable code or validate execution
 * safety. ETF/native-layout subset is explicitly documented; unsupported terms
 * fail before namespace admission. No external function/handle authority. */
BeamBeamStatus beam_beam_program_prepare(BeamAllocDomain *, BeamAtomTable *, const void *, size_t,
                                     BeamBeamProgram **, BeamBeamError *);
void beam_beam_program_destroy(BeamBeamProgram *);
const BeamBeamOp *beam_beam_program_ops(const BeamBeamProgram *);
const BeamBeamImage *beam_beam_program_image(const BeamBeamProgram *);
BeamBeamStatus beam_beam_program_literal(const BeamBeamProgram *, const BeamAtomTable *, Sint, Eterm *);
size_t beam_beam_program_literal_count(const BeamBeamProgram *);
size_t beam_beam_program_dynamic_literal_count(const BeamBeamProgram *);
size_t beam_beam_program_lambda_count(const BeamBeamProgram *);
BeamBeamStatus beam_beam_program_lambda(const BeamBeamProgram *, const BeamAtomTable *, size_t, BeamBeamLambda *);
BeamBeamStatus beam_beam_program_type(const BeamBeamProgram *, size_t, BeamBeamType *);
int beam_beam_program_type_fallback(const BeamBeamProgram *);
#endif
