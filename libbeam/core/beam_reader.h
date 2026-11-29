/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2020-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Adapted from beam_file.c: bounded cursors and compact tagged-number reader.
 */
#ifndef LIBBEAM_CORE_BEAM_READER_H
#define LIBBEAM_CORE_BEAM_READER_H
#include "opcodes.h"
typedef struct { const unsigned char *data; size_t size, pos; } BeamBeamReader;
typedef struct { int tag; Sint word; const unsigned char *bytes; size_t size; } BeamTaggedNumber;
int beam_reader_bytes(BeamBeamReader *, size_t, const unsigned char **);
int beam_reader_u8(BeamBeamReader *, unsigned *);
int beam_reader_u32(BeamBeamReader *, uint32_t *);
int beam_reader_tagged(BeamBeamReader *, BeamTaggedNumber *);
#endif
