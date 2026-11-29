/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_MAP_HAMT_H
#define LIBBEAM_CORE_MAP_HAMT_H
#include "alloc.h"
#include "term.h"
#include "beam_process.h"
#include <stddef.h>
typedef enum { BEAM_HAMT_OK, BEAM_HAMT_MISSING, BEAM_HAMT_WORK_LIMIT, BEAM_HAMT_UNSUPPORTED,
               BEAM_HAMT_INVALID, BEAM_HAMT_NO_MEMORY } BeamHamtStatus;
typedef struct { Eterm key,value; uint64_t hash; } BeamHamtPair;
typedef Eterm *(*BeamHamtAllocate)(void *context,size_t words);
/* Native OTP bitmap-HAMT layout for map sizes above the flatmap threshold.
 * This key profile hashes immediates and proper byte lists. Other key classes
 * and full-hash collisions fail closed. Build allocations belong to the
 * caller's unpublished arena; the caller must reclaim all prefixes on failure.
 */
int beam_hamt_is_root(Eterm);
int beam_hamt_is_node(Eterm);
size_t beam_hamt_size(Eterm);
size_t beam_hamt_boxed_words(const Eterm *);
BeamHamtStatus beam_hamt_hash_key(Eterm,uint64_t *);
BeamHamtStatus beam_hamt_build(BeamHamtPair *,size_t,BeamHamtAllocate,void *,Uint pointer_tag,Eterm *);
BeamHamtStatus beam_hamt_get(BeamProcess *,Eterm,Eterm,Eterm *);
#endif
