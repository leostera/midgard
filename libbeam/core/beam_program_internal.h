/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BEAM_PROGRAM_INTERNAL_H
#define LIBBEAM_CORE_BEAM_PROGRAM_INTERNAL_H
#include "beam_program.h"
#include "beam_reader.h"
#include "binary.h"
#include <string.h>
typedef union BeamPrepBlock {
    struct { union BeamPrepBlock *previous,*next; size_t bytes; } link;
    max_align_t alignment;
} BeamPrepBlock;
typedef struct BeamNamePatch { struct BeamNamePatch *next; BeamBeamBytes name; Eterm *destination; } BeamNamePatch;
typedef struct BeamNameBlock { struct BeamNameBlock *next; size_t used,capacity; BeamNamePatch patches[]; } BeamNameBlock;
typedef struct BeamDynamicLiteral { struct BeamDynamicLiteral *next; Eterm value; Sint index; } BeamDynamicLiteral;
typedef struct BeamProcess BeamProcess;
typedef enum { BEAM_ETF_TEMPORARY, BEAM_ETF_LITERAL } BeamEtfStorage;
typedef struct BeamMapLiteralPatch {
    struct BeamMapLiteralPatch *next;
    Eterm *words;
    Eterm *term_slot;
    size_t size;
    BeamEtfStorage storage;
} BeamMapLiteralPatch;
typedef struct BeamExternalFunPatch {
    struct BeamExternalFunPatch *next;
    Eterm *fun_words;
    Eterm module, function, arity;
} BeamExternalFunPatch;
typedef struct BeamOpBlock { struct BeamOpBlock *next; size_t capacity; BeamBeamOp ops[]; } BeamOpBlock;
typedef struct { Eterm key; BeamBeamArg default_value; size_t declaration_order; } BeamRecordField;
typedef struct { Eterm name; int exported; size_t field_count; BeamRecordField *fields; int has_literal; Sint literal_index; } BeamRecordDefinition;
struct BeamBeamProgram {
    BeamAllocDomain *domain;
    BeamAtomTable *atoms;
    BeamBeamImage *image;
    BeamPrepBlock *blocks;
    BeamOpBlock *op_blocks;
    size_t op_block_capacity;
    BeamOffHeap off_heap;
    size_t bytes, block_count;
    BeamBeamError error;
    int retained;
    BeamAtomTransaction *transaction,*atom_lookup;
    Eterm attributes, compile;
    Eterm *file_atoms;
    BeamNamePatch *names;
    BeamNameBlock *name_blocks;
    size_t name_block_capacity,name_count;
    Eterm *literals;
    size_t literal_count, dynamic_count;
    BeamDynamicLiteral *dynamic;
    BeamExternalFunPatch *external_funs;
    size_t external_fun_count;
    BeamMapLiteralPatch *map_literals;
    BeamBeamLambda *lambdas;
    size_t lambda_count;
    /* Versioned Recs metadata remains non-executable until definitions and
     * instance terms have owned representations. */
    size_t record_count,record_field_count;
    BeamRecordDefinition *records;
    BeamBeamType *types;
    size_t type_count;
    int type_fallback;
    BeamBeamOp *ops, *free_ops;
    size_t op_count;
};
BeamBeamStatus beam_program_begin(BeamAllocDomain *, BeamAtomTable *, const void *, size_t, BeamBeamProgram **, BeamBeamError *);
BeamBeamStatus beam_program_begin_staged(BeamAllocDomain *, BeamAtomTable *, const void *, size_t, BeamBeamProgram **, BeamBeamError *);
BeamBeamStatus beam_program_prepare_staged(BeamBeamProgram *);
BeamBeamStatus beam_program_decode_staged(BeamBeamProgram *);
BeamBeamStatus beam_program_bind_batch(BeamBeamProgram *const *, size_t);
void beam_program_commit(BeamBeamProgram *);
void *beam_palloc(BeamBeamProgram *, size_t, size_t);
void beam_pfree(BeamBeamProgram *, void *);
void beam_program_discard_ops(BeamBeamProgram *, int);
void beam_program_discard_names(BeamBeamProgram *);
int beam_program_allocate_op_block(BeamBeamProgram *, BeamBeamOp **);
int beam_pfail(BeamBeamProgram *, BeamBeamStatus);
int beam_pname(BeamBeamProgram *, BeamBeamBytes, Eterm *);
int beam_pliterals(BeamBeamProgram *);
int beam_pvalidate_maps(BeamBeamProgram *,BeamProcess *meter);
int beam_pmodule_info(BeamBeamProgram *);
int beam_pmetadata(BeamBeamProgram *);
void beam_pbind_records(BeamBeamProgram *);
int beam_pdecode(BeamBeamProgram *);
int beam_pinteger(BeamBeamProgram *, const unsigned char *, size_t, int, BeamEtfStorage, Eterm *);
/* Decode one versioned ETF value; reader.pos reports consumption, leaving any
 * trailing bytes for the caller. Temporary pointers are NOT literal-tagged.
 * Neither storage mode is executable until atom/map/export patches are bound.
 * Input name bytes are borrowed until atom preparation. Failure leaves an
 * unpublished partial arena, which must be discarded, never traversed as terms. */
int beam_pdecode_etf(BeamBeamProgram *,BeamBeamReader *,Eterm *,BeamEtfStorage);
int beam_pdynamic(BeamBeamProgram *, Eterm, Sint *);
#endif
