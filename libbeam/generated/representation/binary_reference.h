/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Exact declarations selected from pinned OTP for flat-64 reference probes.
 * See source manifests under libbeam/core/otp/. Not a capability grant.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
typedef uintptr_t Uint, UWord, Eterm; typedef intptr_t SWord;
typedef uint64_t Uint64; typedef _Atomic Uint erts_refc_t;
#define ERTS_BINARY_STRUCT_ALIGNMENT
#define _TAG_PRIMARY_SIZE	2
#define TAG_PRIMARY_HEADER	0x0
#define _TAG_HEADER_MASK        0x3F
#define _HEADER_ARITY_OFFS      6
#define __MAKE_SUBTAG(Pattern)                                                \
     (((Pattern) << _TAG_PRIMARY_SIZE) & _TAG_HEADER_MASK)
#define SUB_BITS_SUBTAG        __MAKE_SUBTAG(0x9)
#define BIN_REF_SUBTAG         __MAKE_SUBTAG(0xA)
#define _TAG_HEADER_SUB_BITS       (TAG_PRIMARY_HEADER|SUB_BITS_SUBTAG)
#define _TAG_HEADER_BIN_REF        (TAG_PRIMARY_HEADER|BIN_REF_SUBTAG)
#define _make_header(sz,tag) ((Uint)(((Uint)(sz) << _HEADER_ARITY_OFFS) + (tag)))
enum binary_flags {
    BIN_FLAG_MAGIC =            (1 << 0),
    BIN_FLAG_DRV =              (1 << 1),

    /* Whether the binary is writable and/or actively written to. These are
     * valid iff the reference count is 1: any kind of observation, including
     * copying to another process, must clear these flags. */
    BIN_FLAG_WRITABLE =         (1 << 2),
    BIN_FLAG_ACTIVE_WRITER =    (1 << 3),
};
struct binary_internals {
    UWord flags;
    /* Valid iff one of BIN_FLAG_WRITABLE and BIN_FLAG_MAGIC is set. */
    UWord apparent_size;
    erts_refc_t refc;

    ERTS_BINARY_STRUCT_ALIGNMENT
};
typedef struct binary {
    struct binary_internals intern;

    /* For ordinary binaries, this is the size of `orig_bytes`, but for magic
     * binaries this is the memory pressure (!) of the managed resource, as
     * `orig_bytes` stores the structure managing the resource and not the data
     * seen by the user in Erlang. If needed for debugging, the size of said
     * structure can be found in `intern.apparent_size` which is valid iff
     * BIN_FLAG_MAGIC is set.
     *
     * Note that all magic binaries except for NIF resource binaries are seen
     * as (magic) references by the user. */
    SWord orig_size;

    /* Note that this field has to be 8-byte aligned even on 32-bit
     * platforms. Any required padding should be added at the tail of
     * the binary_internals struct above. */
    char orig_bytes[1]; /* to be continued */
} Binary;
typedef struct erl_sub_bits {
    /* Subtag SUB_BITS_SUBTAG. */
    Eterm thing_word;

    /* Combined base pointer and flag field, making room for the flags by
     * truncating the lowest 2 bits from the base pointer and compensating by
     * bumping start/end to match.
     *
     * This means that the base pointer returned from ERTS_GET_BITSTRING and
     * friends is _ONLY_ valid when adjusted by the provided offset.
     *
     * This is placed first to simplify checking whether this is a viable
     * match context. */
    UWord base_flags;

    /* Start and end offset in bits. */
    Uint start;
    Uint end;

    /* Tagged pointer to BinRef or ErlHeapBits, the latter is valid iff this is
     * a match context. */
    Eterm orig;
} ErlSubBits;
typedef struct bin_ref {
    Eterm thing_word;           /* Subtag BIN_REF_SUBTAG. */
    Binary *val;                /* Pointer to Binary structure. */
    struct erl_off_heap_header *next;
} BinRef;
typedef struct erl_heap_bits {
    Eterm thing_word;           /* Subtag HEAP_BITS_SUBTAG. */
    Uint size;
    Eterm data[1];              /* The data in the binary. */
} ErlHeapBits;
#define ERL_BIN_REF_SIZE (sizeof(BinRef)/sizeof(Eterm))
#define ERL_SUB_BITS_SIZE (sizeof(ErlSubBits) / sizeof(Eterm))
#define ERL_REFC_BITS_SIZE (ERL_BIN_REF_SIZE+ERL_SUB_BITS_SIZE)
#define HEADER_SUB_BITS _make_header(ERL_SUB_BITS_SIZE-1,_TAG_HEADER_SUB_BITS)
#define HEADER_BIN_REF _make_header(ERL_BIN_REF_SIZE-1,_TAG_HEADER_BIN_REF)
#define ERL_ONHEAP_BINARY_LIMIT 64
#define ERL_ONHEAP_BITS_LIMIT (ERL_ONHEAP_BINARY_LIMIT * 8)
#define NBYTES(x)  (((Uint64)(x) + (Uint64) 7) >> 3)
#define heap_bin_size__(num_bytes)                                            \
  (sizeof(ErlHeapBits)/sizeof(Eterm) - 1 +                                    \
   ((num_bytes) + sizeof(Eterm) - 1)/sizeof(Eterm))
#define heap_bits_size(num_bits)                                              \
    heap_bin_size__(NBYTES(num_bits))
#define ERL_SUB_BITS_FLAG_MUTABLE ((UWord)(1 << 0))
#define ERL_SUB_BITS_FLAG_VOLATILE ((UWord)(1 << 1))
typedef Binary B; typedef BinRef R; typedef ErlSubBits S;
#define REF_HEADER HEADER_BIN_REF
#define SUB_HEADER HEADER_SUB_BITS
#define WRITABLE BIN_FLAG_WRITABLE
#define ACTIVE BIN_FLAG_ACTIVE_WRITER
#define MUTABLE ERL_SUB_BITS_FLAG_MUTABLE
#define VOLATILE ERL_SUB_BITS_FLAG_VOLATILE
#define LIMIT ERL_ONHEAP_BINARY_LIMIT
#define WORDS(bits) ((bits)<=ERL_ONHEAP_BITS_LIMIT ? heap_bits_size(bits) : ERL_REFC_BITS_SIZE)
