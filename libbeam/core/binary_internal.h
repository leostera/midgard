/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BINARY_INTERNAL_H
#define LIBBEAM_CORE_BINARY_INTERNAL_H
#include "binary.h"
/* Unpublished reference, refcount one. Caller must release or attach to a real
 * BinRef. Payload bytes are uninitialized; no term is published by allocation. */
BeamBinary *beam_binary_allocate(BeamAllocDomain *,size_t);
void beam_sub_bits_init(BeamSubBits *,Uint,Eterm,const void *,Uint,Uint);
/* Transfer one initialized, unpublished immutable backing into a BinRef/SubBits pair.
 * Caller reserves BEAM_REFC_BITS_WORDS and checks offheap capacity accounting.
 * No allocation/failure; flags are 0 or TAG_LITERAL_PTR. */
Eterm beam_binary_wrap(BeamOffHeap *,Eterm **,BeamBinary *,size_t bits,Uint flags);
/* Full-copy GC only, after normal sweep. No allocation/shrink after forwarding. */
void beam_writable_sweep(BeamOffHeap *,BeamOffHeap *);
#endif
