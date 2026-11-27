/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BEAM_IMAGE_H
#define LIBBEAM_CORE_BEAM_IMAGE_H
#include "alloc.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define BEAM_BEAM_ID(a,b,c,d) (((uint32_t)(a)<<24)|((uint32_t)(b)<<16)|((uint32_t)(c)<<8)|(uint32_t)(d))
#define BEAM_BEAM_MAX_BYTES ((size_t)64 * 1024 * 1024)
typedef struct BeamBeamImage BeamBeamImage;
typedef struct { const unsigned char *data; size_t size; } BeamBeamBytes;
typedef struct { uint32_t atom, arity, label; } BeamBeamExport;
typedef struct { uint32_t module, function, arity; } BeamBeamImport;
typedef struct {
    uint32_t atom_count, import_count, export_count;
    uint32_t max_opcode, label_count, function_count;
    BeamBeamBytes code;
} BeamBeamImageInfo;
typedef enum {
    BEAM_BEAM_OK, BEAM_BEAM_INVALID_ARGUMENT, BEAM_BEAM_BAD_FORMAT,
    BEAM_BEAM_UNSUPPORTED, BEAM_BEAM_LIMIT, BEAM_BEAM_NO_MEMORY, BEAM_BEAM_NOT_FOUND
} BeamBeamStatus;
/* Structural metadata preparation, NOT executable code loading/validation.
 * Copies input. Valid output is NULL on failure; domain remains usable.
 * No I/O, atom interning, bytecode execution, worker creation or global state.
 * Caller serializes operations and keeps domain alive until image destruction.
 */
BeamBeamStatus beam_beam_image_create(BeamAllocDomain *, const void *, size_t, BeamBeamImage **);
void beam_beam_image_destroy(BeamBeamImage *);
/* All returned pointers/views borrow the image. Drop them before destroying it.
 * Atom numbers are file-local and one-based; atom 1 is the module name.
 * Import/export entry indices are zero-based. Unknown chunks remain accessible;
 * lookup returns the last occurrence, as upstream does. Required duplicates fail.
 */
const BeamBeamImageInfo *beam_beam_image_info(const BeamBeamImage *);
BeamBeamStatus beam_beam_image_atom(const BeamBeamImage *, uint32_t, BeamBeamBytes *);
BeamBeamStatus beam_beam_image_export(const BeamBeamImage *, uint32_t, BeamBeamExport *);
BeamBeamStatus beam_beam_image_import(const BeamBeamImage *, uint32_t, BeamBeamImport *);
BeamBeamStatus beam_beam_image_chunk(const BeamBeamImage *, uint32_t, BeamBeamBytes *);
#ifdef __cplusplus
}
#endif
#endif
