/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1999-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BIT_WRITER_H
#define LIBBEAM_CORE_BIT_WRITER_H
#include "term.h"
typedef struct {
    unsigned char *data;
    size_t capacity; /* Bytes in the caller-owned initialized writable span. */
    size_t offset;   /* Next bit, MSB-first within each byte. */
} BeamBitWriter;
typedef enum { BEAM_BITS_BIG_ENDIAN, BEAM_BITS_LITTLE_ENDIAN } BeamBitEndian;
typedef enum { BEAM_BITS_OK, BEAM_BITS_BADARG, BEAM_BITS_NO_SPACE, BEAM_BITS_INVALID, BEAM_BITS_ENVIRONMENT } BeamBitWriteStatus;
typedef enum { BEAM_FLOAT_NONE, BEAM_FLOAT_TYPE, BEAM_FLOAT_NO_FLOAT, BEAM_FLOAT_SIZE } BeamBitFloatError;
typedef struct { BeamBitWriteStatus status; BeamBitFloatError error; } BeamBitFloatResult;
/* Native segment writers. Valid owned input terms; output must not overwrite
 * input-term metadata or numeric storage. Binary/string data windows follow
 * the bit-range sharing rules below. No allocation, collection
 * or input-term retention; the caller's writer borrows the output span. No
 * instruction/BIF admission. Every refusal preserves the cursor and bytes;
 * successful writes preserve bits outside the segment, including its tail.
 * The caller owns/protects both terms and initialized output throughout. */
BeamBitWriteStatus beam_bit_writer_init(BeamBitWriter *,unsigned char *,size_t);
BeamBitWriteStatus beam_bits_put_integer(BeamBitWriter *,Eterm,size_t,BeamBitEndian);
BeamBitWriteStatus beam_bits_put_utf8(BeamBitWriter *,Eterm);
BeamBitWriteStatus beam_bits_put_utf16(BeamBitWriter *,Eterm,BeamBitEndian);
BeamBitWriteStatus beam_bits_put_utf32(BeamBitWriter *,Eterm,BeamBitEndian);
/* Byte strings and binary windows may share a boundary byte with disjoint
 * destination bits, or be the identical bit range (no-op plus cursor advance).
 * All other overlapping bit ranges are refused before mutation.
 * binary_all accepts native language units 1..256, requiring exact divisibility.
 * No process reductions are charged here: future dispatch owns that accounting. */
BeamBitWriteStatus beam_bits_put_string(BeamBitWriter *,const unsigned char *,size_t);
BeamBitWriteStatus beam_bits_put_binary(BeamBitWriter *,Eterm,size_t);
BeamBitWriteStatus beam_bits_put_binary_all(BeamBitWriter *,Eterm,unsigned);
/* Native 16/32/64-bit float fields. Narrowing overflow encodes infinity (it is
 * not an Erlang float result). Input floats must be finite. Scoped default IEEE
 * environment is restored before publication; environment failure never writes
 * and is distinct from badarg. Failed restoration cannot promise restored fenv. */
BeamBitFloatResult beam_bits_put_float(BeamBitWriter *,Eterm,size_t,BeamBitEndian);
#endif
