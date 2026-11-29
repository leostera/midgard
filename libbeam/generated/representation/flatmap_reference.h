/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Exact declarations selected from pinned OTP for flat-64 reference probes.
 * See source manifests under libbeam/core/otp/. Not a capability grant.
 */
#include "term.h"
typedef uint16_t Uint16;
typedef struct flatmap_s {
    Eterm thing_word;
    Uint  size;
    Eterm keys;      /* tuple */
} flatmap_t;
#define MAP_HEADER_TAG_SZ                 (2)
#define MAP_HEADER_ARITY_SZ               (8)
#define MAP_HEADER_TAG_FLATMAP_HEAD       (0x0)
#define _TAG_HEADER_MAP	           (TAG_PRIMARY_HEADER|MAP_SUBTAG)
#define make_flatmap(x)               make_boxed((Eterm*)(x))
#define MAP_HEADER(hp, sz, keys)                \
    ((hp)[0] = MAP_HEADER_FLATMAP,              \
     (hp)[1] = sz,                              \
     (hp)[2] = keys)
#define MAP_SZ(sz) (MAP_HEADER_FLATMAP_SZ + 2*sz + !!sz)
#define MAP3_SZ MAP_SZ(3)
#define MAP3(hp, k1, v1, k2, v2, k3, v3)                \
    (MAP_HEADER(hp, 3, TUPLE3(hp+3+MAP_HEADER_FLATMAP_SZ, k1, k2, k3)), \
     (hp)[MAP_HEADER_FLATMAP_SZ+0] = v1,                                \
     (hp)[MAP_HEADER_FLATMAP_SZ+1] = v2,                                \
     (hp)[MAP_HEADER_FLATMAP_SZ+2] = v3,                                \
     make_flatmap(hp))
#define MAKE_MAP_HEADER(Type,Arity,Val) \
    (_make_header(((((Uint16)(Val)) << MAP_HEADER_ARITY_SZ) | \
     (Arity)) << MAP_HEADER_TAG_SZ | (Type) , _TAG_HEADER_MAP))
#define MAP_HEADER_FLATMAP \
    MAKE_MAP_HEADER(MAP_HEADER_TAG_FLATMAP_HEAD,0x1,0x0)
#define MAP_HEADER_FLATMAP_SZ  (sizeof(flatmap_t) / sizeof(Eterm))
#define BSC_APPEND              0
#define BSC_PRIVATE_APPEND      1
#define BSC_BINARY              2
#define BSC_BINARY_FIXED_SIZE   3
#define BSC_BINARY_ALL          4
#define BSC_FLOAT               5
#define BSC_FLOAT_FIXED_SIZE    6
#define BSC_INTEGER             7
#define BSC_INTEGER_FIXED_SIZE  8
#define BSC_STRING              9
#define BSC_UTF8               10
#define BSC_UTF16              11
#define BSC_UTF32              12
typedef flatmap_t M;
#define WORDS MAP3_SZ
#define BUILD MAP3
#define K_APPEND BSC_APPEND
#define K_PRIVATE BSC_PRIVATE_APPEND
#define K_BINARY BSC_BINARY
#define K_BINARY_FIXED BSC_BINARY_FIXED_SIZE
#define K_ALL BSC_BINARY_ALL
#define K_FLOAT BSC_FLOAT
#define K_FLOAT_FIXED BSC_FLOAT_FIXED_SIZE
#define K_INTEGER BSC_INTEGER
#define K_INTEGER_FIXED BSC_INTEGER_FIXED_SIZE
#define K_STRING BSC_STRING
#define K_UTF8 BSC_UTF8
#define K_UTF16 BSC_UTF16
#define K_UTF32 BSC_UTF32
