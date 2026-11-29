/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1999-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Selected erl_binary.h / erl_bits.h / erl_message.h layouts. Native payloads
 * are retained by real heap/literal BinRefs; writable terms are process-owned.
 */
#ifndef LIBBEAM_CORE_BINARY_H
#define LIBBEAM_CORE_BINARY_H
#include "alloc.h"
#include "term.h"
#include <stdatomic.h>

#define BEAM_ONHEAP_BINARY_LIMIT 64u
#define BEAM_MAX_BINARY_BYTES (64u * 1024u * 1024u)
#define BEAM_BINARY_WRITABLE ((Uint)1<<2)
#define BEAM_BINARY_ACTIVE_WRITER ((Uint)1<<3)
#define BEAM_SUB_MUTABLE ((Uint)1)
#define BEAM_SUB_VOLATILE ((Uint)2)
#define BEAM_SUB_WRITABLE (BEAM_SUB_MUTABLE|BEAM_SUB_VOLATILE)

typedef struct {
    struct {
        Uint flags, apparent_size;
        _Atomic Uint refc;
    } intern;
    Sint orig_size;
    unsigned char orig_bytes[];
} BeamBinary;
typedef struct BeamBinRef {
    Eterm thing_word;
    BeamBinary *val;
    struct BeamBinRef *next;
} BeamBinRef;
typedef struct {
    Eterm thing_word;
    Uint base_flags, start, end;
    Eterm orig;
} BeamSubBits;
typedef struct {
    BeamBinRef *first;
    uint64_t overhead; /* allocated payload words, as in ErlOffHeap */
} BeamOffHeap;

#define BEAM_BIN_REF_WORDS (sizeof(BeamBinRef)/sizeof(Eterm))
#define BEAM_SUB_BITS_WORDS (sizeof(BeamSubBits)/sizeof(Eterm))
#define BEAM_REFC_BITS_WORDS (BEAM_BIN_REF_WORDS+BEAM_SUB_BITS_WORDS)
#define BEAM_BITSTRING_TAIL_HEAP_NEED 10
#define BEAM_HEADER_BIN_REF _make_header(BEAM_BIN_REF_WORDS-1,BIN_REF_SUBTAG)
#define BEAM_HEADER_SUB_BITS _make_header(BEAM_SUB_BITS_WORDS-1,SUB_BITS_SUBTAG)
_Static_assert(sizeof(_Atomic Uint)==sizeof(Uint), "native reference-count word");
_Static_assert(offsetof(BeamBinary,orig_size)==3*sizeof(Eterm), "native binary header");
_Static_assert(offsetof(BeamBinary,orig_bytes)==4*sizeof(Eterm), "native binary payload alignment");
_Static_assert(BEAM_BIN_REF_WORDS==3 && offsetof(BeamBinRef,next)==2*sizeof(Eterm), "native offheap link");
_Static_assert(BEAM_SUB_BITS_WORDS==5 && offsetof(BeamSubBits,orig)==4*sizeof(Eterm), "native sub-bits root");

/* Internal serialized interfaces. Sizes/terms refer to valid owned storage.
 * Only the reference counter is atomic; this does NOT make domains thread safe.
 * A domain cannot be destroyed while any binary allocated in it remains live.
 */
size_t beam_binary_allocation_size(size_t bytes); /* zero when over the profile limit */
int beam_binary_retain(BeamBinary *); /* immutable only; checked overflow/refusal */
void beam_binary_release(BeamBinary *);
size_t beam_bitstring_heap_words(size_t bits);
/* Caller reserves the returned heap size. No heap/list/output mutation on failure.
 * Copies source bytes, masks trailing unused bits; flags is 0 or TAG_LITERAL_PTR. */
BeamAllocStatus beam_bitstring_build(BeamAllocDomain *,BeamOffHeap *,Eterm **heap,
                                const void *bytes,size_t bits,Uint flags,Eterm *out);
/* Drop references before freeing their heap/arena. The stop node is an existing
 * chain prefix checkpoint, used to undo construction/copy without allocation. */
void beam_offheap_rollback(BeamOffHeap *,BeamBinRef *stop);
void beam_offheap_clear(BeamOffHeap *);
void beam_offheap_sweep(BeamOffHeap *); /* after forwarding; before old heap release */
/* Copy a SubBits with immutable backing and its BinRef, like copy_struct.
 * Frozen volatile views resolve/canonicalize the destination only. Pin writable
 * backing explicitly before copying; no mutation of the source on failure. */
int beam_bitstring_copy_ref(const BeamSubBits *,BeamOffHeap *,Eterm **heap,Eterm *out);
BeamAllocStatus beam_bitstring_tail(BeamAllocDomain *,BeamOffHeap *,Eterm **heap,
                                const BeamSubBits *,Eterm *out);
BeamAllocStatus beam_bitstring_slice(BeamAllocDomain *,BeamOffHeap *,Eterm **heap,
                                 const BeamSubBits *,size_t bits,Eterm *out);

typedef struct {
    const unsigned char *data;
    size_t bit_offset, bit_size;
} BeamBitstringView;
/* Borrowed until collection/mutation/destruction. Valid owned terms only, not
 * an arbitrary-word validator. False for non-bitstrings; clears the view. */
int beam_bitstring_view(Eterm,BeamBitstringView *);
/* Read-only byte-length predicate; starting bit alignment is irrelevant. */
int beam_is_binary(Eterm);
/* Explicit native pin before sharing/immutable flat-copy. Infallible for valid
 * bitstrings: revokes backing mutability and canonicalizes this view. Capacity
 * is retained until final release; other volatile views still resolve via BinRef.
 * A frozen reference may remain on its process writable chain until GC. */
int beam_bitstring_pin(Eterm);
#endif
