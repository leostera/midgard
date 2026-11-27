/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2014-2025. All Rights Reserved.
 * Copyright Ericsson AB 2000-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native flatmap construction and shared flatmap/HAMT shape helpers.
 */
#ifndef LIBBEAM_CORE_FLATMAP_H
#define LIBBEAM_CORE_FLATMAP_H
#include "term.h"
#include <stdlib.h>
typedef struct { Eterm thing_word; Uint size; Eterm keys; } BeamFlatMap;
#define BEAM_FLATMAP_HEADER _make_header(1u<<2,MAP_SUBTAG)
#define BEAM_FLATMAP_WORDS 3u
#define BEAM_MAP_HEADER_TYPE(header) (((header)>>_HEADER_ARITY_OFFS)&3u)
#define BEAM_MAP_HEADER_VALUE(header) (((header)>>16)&0xffffu)
#define BEAM_MAP_HEAD_ARRAY_TYPE 2u
#define BEAM_MAP_HEAD_BITMAP_TYPE 3u
#define BEAM_MAP_NODE_BITMAP_TYPE 1u
#define BEAM_MAP_HEADER_IS_HAMT(header) ((header)!=BEAM_FLATMAP_HEADER && \
    (((header)&_HEADER_SUBTAG_MASK)==MAP_SUBTAG))
#define BEAM_FLATMAP_MAX_SIZE 32u
#define BEAM_MAP3_WORDS 10u
_Static_assert(sizeof(BeamFlatMap)==3*sizeof(Eterm), "native flatmap prefix");
static inline int beam_is_flatmap(Eterm term)
{ return is_boxed(term) && boxed_val(term)[0]==BEAM_FLATMAP_HEADER; }
_Static_assert(offsetof(BeamFlatMap,keys)==2*sizeof(Eterm), "native flatmap keys root");
/* Valid owned flatmaps only. Keys are a tuple of exactly size unique,
 * term-ordered keys. This helper excludes HAMTs; generic traversal uses
 * beam_map_object_words and its companion child-access helpers below. */
static inline size_t beam_flatmap_words(const Eterm *p)
{
    if(p[0]!=BEAM_FLATMAP_HEADER || p[1]>BEAM_FLATMAP_MAX_SIZE) abort();
    return BEAM_FLATMAP_WORDS+(size_t)p[1];
}
static inline unsigned beam_map_bitmap_count(unsigned bitmap)
{
    unsigned count=0; for(;bitmap;bitmap&=bitmap-1) ++count; return count;
}
static inline int beam_map_is_hamt_root_header(Eterm header)
{
    unsigned type=BEAM_MAP_HEADER_TYPE(header);
    return BEAM_MAP_HEADER_IS_HAMT(header) &&
        (type==BEAM_MAP_HEAD_ARRAY_TYPE || type==BEAM_MAP_HEAD_BITMAP_TYPE);
}
static inline int beam_map_is_hamt_node_header(Eterm header)
{
    return BEAM_MAP_HEADER_IS_HAMT(header) && BEAM_MAP_HEADER_TYPE(header)==BEAM_MAP_NODE_BITMAP_TYPE;
}
static inline size_t beam_map_object_words(const Eterm *p)
{
    Eterm header=p[0]; unsigned type=BEAM_MAP_HEADER_TYPE(header),bits=BEAM_MAP_HEADER_VALUE(header);
    if(header==BEAM_FLATMAP_HEADER) return beam_flatmap_words(p);
    if(!BEAM_MAP_HEADER_IS_HAMT(header)) abort();
    if(type==BEAM_MAP_HEAD_ARRAY_TYPE) return 18;
    if(type==BEAM_MAP_HEAD_BITMAP_TYPE) return 2u+beam_map_bitmap_count(bits);
    if(type==BEAM_MAP_NODE_BITMAP_TYPE) return 1u+beam_map_bitmap_count(bits);
    abort();
}
static inline size_t beam_map_object_child_offset(const Eterm *p)
{
    if(p[0]==BEAM_FLATMAP_HEADER || beam_map_is_hamt_root_header(p[0])) return 2;
    if(beam_map_is_hamt_node_header(p[0])) return 1;
    abort();
}
static inline size_t beam_map_object_child_count(const Eterm *p)
{
    if(p[0]==BEAM_FLATMAP_HEADER) return (size_t)p[1]+1;
    if(BEAM_MAP_HEADER_TYPE(p[0])==BEAM_MAP_HEAD_ARRAY_TYPE && beam_map_is_hamt_root_header(p[0])) return 16;
    if(beam_map_is_hamt_root_header(p[0]) || beam_map_is_hamt_node_header(p[0]))
        return beam_map_bitmap_count(BEAM_MAP_HEADER_VALUE(p[0]));
    abort();
}
/* Native MAP3: caller reserves ten words and supplies already sorted keys.
 * No allocation or collection; argument terms remain owned by their parents. */
static inline Eterm beam_map3(Eterm *hp,Eterm k1,Eterm v1,Eterm k2,Eterm v2,Eterm k3,Eterm v3)
{
    hp[0]=BEAM_FLATMAP_HEADER; hp[1]=3;
    hp[2]=TUPLE3(hp+6,k1,k2,k3);
    hp[3]=v1; hp[4]=v2; hp[5]=v3;
    return make_boxed(hp);
}
#endif
