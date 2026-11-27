/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2014-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Bounded native flatmap consumers and constructors; no HAMT implementation.
 */
#include "process_internal.h"
#include "map_runtime.h"
#include "flatmap.h"
#include "map_hamt.h"
#include "binary_match.h"
#include "term_compare.h"

typedef struct { Eterm key,value; } BeamMapPair;
typedef struct { Eterm *words,*keys,*values; size_t size; } BeamMapView;

static BeamMapStatus allocation_status(BeamProcess *process)
{
    BeamAllocStatus failure=beam_alloc_domain_failure(process->entry_module->space->domain);
    if(failure==BEAM_ALLOC_WORK_LIMIT) return BEAM_MAP_WORK_LIMIT;
    if(failure==BEAM_ALLOC_LIMIT) return BEAM_MAP_LIMIT;
    if(failure==BEAM_ALLOC_NO_MEMORY || process->status==BEAM_PROCESS_NO_MEMORY) return BEAM_MAP_NO_MEMORY;
    return BEAM_MAP_LIMIT;
}
static BeamMapStatus charge(BeamProcess *process,uint64_t units)
{
    if(!process) return BEAM_MAP_OK; /* loader-time comparisons are artifact-bounded */
    if(!beam_work_domain_charge(process->entry_module->space->domain,units)) return allocation_status(process);
    if(units>UINTPTR_MAX-process->last_native_cost) process->last_native_cost=UINTPTR_MAX;
    else process->last_native_cost+=(Uint)units;
    return BEAM_MAP_OK;
}
static int keys_tuple(Eterm term,Eterm **keys,size_t *size)
{
    Eterm *tuple;
    if(!is_tuple(term)) return 0;
    tuple=tuple_val(term);
    *size=(size_t)arityval(tuple[0]);
    *keys=tuple+1;
    return *size<=BEAM_FLATMAP_MAX_SIZE;
}
static BeamMapStatus hamt_status(BeamHamtStatus status)
{
    switch(status) {
    case BEAM_HAMT_OK:return BEAM_MAP_OK;
    case BEAM_HAMT_MISSING:return BEAM_MAP_MISSING;
    case BEAM_HAMT_WORK_LIMIT:return BEAM_MAP_WORK_LIMIT;
    case BEAM_HAMT_NO_MEMORY:return BEAM_MAP_NO_MEMORY;
    case BEAM_HAMT_INVALID:return BEAM_MAP_INVALID;
    default:return BEAM_MAP_UNSUPPORTED;
    }
}
static int small_map(Eterm term,BeamMapView *view)
{
    Eterm *words,*keys; size_t size,key_count;
    if(!is_boxed(term)) return 0;
    words=boxed_val(term);
    if(words[0]!=BEAM_FLATMAP_HEADER) return 0;
    size=(size_t)words[1];
    (void)beam_flatmap_words(words);
    if(!keys_tuple(words[2],&keys,&key_count) || key_count!=size) return 0;
    if(view) *view=(BeamMapView){words,keys,words+BEAM_FLATMAP_WORDS,size};
    return 1;
}

/* This ordering covers the atom and byte-string keys used by the admitted
 * application profile, plus small integer keys. Other same-rank compound keys
 * are rejected rather than assigned a guessed order. */
static int key_rank(Eterm term)
{
    if(is_small(term)) return 0;
    if(is_atom(term)) return 1;
    if(is_pid(term)) return 2;
    if(is_boxed(term)) {
        Eterm header=*boxed_val(term);
        if((header&_HEADER_SUBTAG_MASK)==FUN_SUBTAG) return 3;
        if(is_arity_value(header)) return 4;
        if(header==BEAM_FLATMAP_HEADER || beam_map_is_hamt_root_header(header)) return 5;
        if((header&_HEADER_SUBTAG_MASK)==POS_BIG_SUBTAG ||
           (header&_HEADER_SUBTAG_MASK)==NEG_BIG_SUBTAG ||
           (header&_HEADER_SUBTAG_MASK)==FLOAT_SUBTAG) return 0;
        if((header&_HEADER_SUBTAG_MASK)==HEAP_BITS_SUBTAG || header==BEAM_HEADER_SUB_BITS) return 8;
        if((header&_HEADER_SUBTAG_MASK)==REF_SUBTAG) return 2;
    }
    if(is_nil(term)) return 6;
    if(is_list(term)) return 7;
    return -1;
}
static BeamMapStatus compare_bitstrings(BeamProcess *process,Eterm left,Eterm right,int *order)
{
    BeamBitstringView a,b;
    uint64_t common;
    if(!beam_bitstring_view(left,&a) || !beam_bitstring_view(right,&b)) return BEAM_MAP_INVALID;
    common=a.bit_size<b.bit_size?a.bit_size:b.bit_size;
    if(common && charge(process,beam_work_bulk_units((common+7)/8))!=BEAM_MAP_OK)
        return process?allocation_status(process):BEAM_MAP_WORK_LIMIT;
    for(uint64_t bit=0;bit<common;++bit) {
        unsigned av=(a.data[bit/8]>>(7-(bit%8)))&1u;
        unsigned bv=(b.data[bit/8]>>(7-(bit%8)))&1u;
        if(av!=bv) { *order=av<bv?-1:1; return BEAM_MAP_OK; }
    }
    *order=a.bit_size<b.bit_size?-1:a.bit_size>b.bit_size?1:0;
    return BEAM_MAP_OK;
}
static BeamMapStatus compare_keys_depth(BeamProcess *process,Eterm left,Eterm right,int *order,unsigned depth)
{
    int a,b;
    if(depth>128) return BEAM_MAP_UNSUPPORTED;
    if(!order) return BEAM_MAP_INVALID;
    *order=0;
    if(charge(process,1)!=BEAM_MAP_OK) return allocation_status(process);
    if(left==right) return BEAM_MAP_OK;
    a=key_rank(left); b=key_rank(right);
    if(a<0 || b<0) return BEAM_MAP_UNSUPPORTED;
    if(a!=b) { *order=a<b?-1:1; return BEAM_MAP_OK; }
    if(a==0 && is_small(left) && is_small(right)) {
        Sint x=signed_val(left),y=signed_val(right);
        *order=x<y?-1:x>y?1:0; return BEAM_MAP_OK;
    }
    if(a==1) {
        Uint x=atom_val(left),y=atom_val(right);
        *order=x<y?-1:x>y?1:0; return BEAM_MAP_OK;
    }
    if(a==4) {
        Eterm *left_tuple=tuple_val(left),*right_tuple=tuple_val(right);
        Uint left_arity=(Uint)arityval(left_tuple[0]),right_arity=(Uint)arityval(right_tuple[0]);
        if(left_arity!=right_arity) { *order=left_arity<right_arity?-1:1; return BEAM_MAP_OK; }
        for(Uint i=1;i<=left_arity;++i) {
            BeamMapStatus status=compare_keys_depth(process,left_tuple[i],right_tuple[i],order,depth+1);
            if(status!=BEAM_MAP_OK || *order) return status;
        }
        return BEAM_MAP_OK;
    }
    if(a==7) {
        Eterm left_tail=left,right_tail=right;
        while(is_list(left_tail) && is_list(right_tail)) {
            Eterm *left_cell=list_val(left_tail),*right_cell=list_val(right_tail);
            BeamMapStatus status=compare_keys_depth(process,left_cell[0],right_cell[0],order,depth+1);
            if(status!=BEAM_MAP_OK || *order) return status;
            left_tail=left_cell[1]; right_tail=right_cell[1];
        }
        if(left_tail==right_tail) { *order=0; return BEAM_MAP_OK; }
        return compare_keys_depth(process,left_tail,right_tail,order,depth+1);
    }
    if(a==8) return compare_bitstrings(process,left,right,order);
    return BEAM_MAP_UNSUPPORTED;
}
static BeamMapStatus compare_keys(BeamProcess *process,Eterm left,Eterm right,int *order)
{ return compare_keys_depth(process,left,right,order,0); }
BeamMapStatus beam_map_compare_literals(Eterm left,Eterm right,int *order)
{ return compare_keys(NULL,left,right,order); }
BeamMapStatus beam_map_compare_keys(BeamProcess *process,Eterm left,Eterm right,int *order)
{ return compare_keys(process,left,right,order); }
static BeamMapStatus find_key(BeamProcess *process,const BeamMapView *map,Eterm key,size_t *index)
{
    for(size_t i=0;i<map->size;++i) {
        int order;
        BeamMapStatus status=compare_keys(process,map->keys[i],key,&order);
        if(status!=BEAM_MAP_OK) return status;
        if(!order) { *index=i; return BEAM_MAP_OK; }
    }
    return BEAM_MAP_MISSING;
}
static BeamMapStatus reserve_words(BeamProcess *process,size_t words,size_t live)
{
    size_t before;
    if(!process || live>MAX_REG) return BEAM_MAP_INVALID;
    if(words>process->heap_reserved) process->heap_reserved=words;
    before=process->collections;
    if(!beam_heap_reserve(process,words,live)) return allocation_status(process);
    if(before!=process->collections) {
        Uint cost=process->last_gc_cost;
        if(cost>UINTPTR_MAX-process->last_native_cost) process->last_native_cost=UINTPTR_MAX;
        else process->last_native_cost+=cost;
    }
    return BEAM_MAP_OK;
}
BeamMapStatus beam_map_reserve(BeamProcess *process,size_t maximum_words,size_t live)
{ return reserve_words(process,maximum_words,live); }

static size_t key_tuple_words(size_t count) { return count?count+1:2; }
static BeamMapStatus commit_map(BeamProcess *process,const Eterm *keys,const Eterm *values,
                              size_t count,Eterm reused_keys,int reuse_key_tuple,Eterm *result)
{
    size_t map_words,total_words;
    Eterm *map,*tuple=NULL;
    BeamMapStatus status;
    if(!process || !result || count>BEAM_FLATMAP_MAX_SIZE || (count && (!keys || !values)))
        return BEAM_MAP_UNSUPPORTED;
    if(!beam_size_add(BEAM_FLATMAP_WORDS,count,&map_words)) return BEAM_MAP_LIMIT;
    total_words=map_words;
    if(!reuse_key_tuple && !beam_size_add(total_words,key_tuple_words(count),&total_words)) return BEAM_MAP_LIMIT;
    if(reuse_key_tuple) {
        Eterm *existing; size_t existing_count;
        if(!keys_tuple(reused_keys,&existing,&existing_count) || existing_count!=count ||
           (count && memcmp(existing,keys,count*sizeof(Eterm)))) return BEAM_MAP_INVALID;
    }
    if(total_words>process->heap_reserved || (size_t)(process->stop-process->htop)<total_words+S_RESERVED)
        return BEAM_MAP_INVALID;
    status=charge(process,total_words+beam_work_bulk_units(total_words));
    if(status!=BEAM_MAP_OK) return status;
    map=process->htop;
    map[0]=BEAM_FLATMAP_HEADER; map[1]=count;
    if(reuse_key_tuple) map[2]=reused_keys;
    else {
        tuple=map+map_words;
        tuple[0]=count?make_arityval(count):make_arityval_zero();
        if(!count) tuple[1]=THE_NON_VALUE;
        else for(size_t i=0;i<count;++i) tuple[i+1]=keys[i];
        map[2]=make_tuple(tuple);
    }
    for(size_t i=0;i<count;++i) map[BEAM_FLATMAP_WORDS+i]=values[i];
    process->htop+=total_words;
    process->heap_reserved-=total_words;
    *result=make_boxed(map);
    return BEAM_MAP_OK;
}

BeamMapStatus beam_map_is_map(Eterm term,int *result)
{
    if(!result) return BEAM_MAP_INVALID;
    *result=0;
    if(!is_boxed(term) || (boxed_val(term)[0]&_HEADER_SUBTAG_MASK)!=MAP_SUBTAG) return BEAM_MAP_OK;
    if(beam_hamt_is_root(term)) {
        if(beam_hamt_size(term)<=BEAM_FLATMAP_MAX_SIZE) return BEAM_MAP_INVALID;
        *result=1; return BEAM_MAP_OK;
    }
    BeamMapView view;
    if(!small_map(term,&view)) return BEAM_MAP_INVALID;
    *result=1; return BEAM_MAP_OK;
}

BeamMapStatus beam_map_reservation_words(Eterm map_term,size_t updates,int exact,size_t *words)
{
    BeamMapView map; size_t count,total;
    if(!words || !small_map(map_term,&map) || updates>BEAM_FLATMAP_MAX_SIZE) return BEAM_MAP_UNSUPPORTED;
    if(exact) count=map.size;
    else count=updates>BEAM_FLATMAP_MAX_SIZE-map.size?BEAM_FLATMAP_MAX_SIZE:map.size+updates;
    if(exact) {
        if(!beam_size_add(BEAM_FLATMAP_WORDS,count,&total)) return BEAM_MAP_LIMIT;
    } else {
        if(!beam_size_add(BEAM_FLATMAP_WORDS,count,&total) ||
           !beam_size_add(total,key_tuple_words(count),&total)) return BEAM_MAP_LIMIT;
    }
    *words=total; return BEAM_MAP_OK;
}

BeamMapStatus beam_map_find(BeamProcess *process,Eterm map_term,Eterm key,Eterm *value)
{
    BeamMapView map; size_t index; BeamMapStatus status;
    if(!value) return BEAM_MAP_INVALID;
    *value=THE_NON_VALUE;
    if(charge(process,1)!=BEAM_MAP_OK) return allocation_status(process);
    if(beam_hamt_is_root(map_term))
        return hamt_status(beam_hamt_get(process,map_term,key,value));
    if(!small_map(map_term,&map)) return BEAM_MAP_UNSUPPORTED;
    status=find_key(process,&map,key,&index);
    if(status==BEAM_MAP_OK) *value=map.values[index];
    return status;
}

BeamMapStatus beam_map_create(BeamProcess *process,const Eterm *keys,const Eterm *values,
                          size_t count,Eterm *result)
{
    BeamMapPair pairs[BEAM_FLATMAP_MAX_SIZE];
    Eterm sorted_keys[BEAM_FLATMAP_MAX_SIZE],sorted_values[BEAM_FLATMAP_MAX_SIZE];
    size_t unique=0;
    BeamMapStatus status;
    if(count>BEAM_FLATMAP_MAX_SIZE || (count && (!keys || !values))) return BEAM_MAP_UNSUPPORTED;
    status=charge(process,beam_work_bulk_units(count)); if(status!=BEAM_MAP_OK) return status;
    for(size_t i=0;i<count;++i) pairs[i]=(BeamMapPair){keys[i],values[i]};
    /* Stable insertion sort preserves the source order of duplicate keys, so
     * the last evaluated association supplies the published value. */
    for(size_t i=1;i<count;++i) {
        BeamMapPair pair=pairs[i]; size_t j=i;
        while(j) {
            int order;
            status=compare_keys(process,pairs[j-1].key,pair.key,&order);
            if(status!=BEAM_MAP_OK) return status;
            if(order<=0) break;
            pairs[j]=pairs[j-1]; --j;
        }
        pairs[j]=pair;
    }
    for(size_t i=0;i<count;++i) {
        if(unique) {
            int order;
            status=compare_keys(process,sorted_keys[unique-1],pairs[i].key,&order);
            if(status!=BEAM_MAP_OK) return status;
            if(!order) { sorted_values[unique-1]=pairs[i].value; continue; }
        }
        sorted_keys[unique]=pairs[i].key; sorted_values[unique]=pairs[i].value; ++unique;
    }
    return commit_map(process,sorted_keys,sorted_values,unique,NIL,0,result);
}

BeamMapStatus beam_map_create_literal(BeamProcess *process,Eterm keys,const Eterm *values,
                                  size_t count,Eterm *result)
{
    Eterm *literal_keys,ordered_keys[BEAM_FLATMAP_MAX_SIZE]; size_t literal_count;
    if(!keys_tuple(keys,&literal_keys,&literal_count) || literal_count!=count ||
       count>BEAM_FLATMAP_MAX_SIZE || (count && !values)) return BEAM_MAP_UNSUPPORTED;
    if(count) memcpy(ordered_keys,literal_keys,count*sizeof(Eterm));
    return beam_map_create(process,ordered_keys,values,count,result);
}

BeamMapStatus beam_map_update_assoc(BeamProcess *process,Eterm map_term,const Eterm *keys,
                                const Eterm *values,size_t count,Eterm *result)
{
    BeamMapView map;
    Eterm out_keys[BEAM_FLATMAP_MAX_SIZE],out_values[BEAM_FLATMAP_MAX_SIZE];
    size_t out_count;
    BeamMapStatus status;
    if(!result) return BEAM_MAP_INVALID;
    if(!small_map(map_term,&map)) return BEAM_MAP_UNSUPPORTED;
    if(count>BEAM_FLATMAP_MAX_SIZE || (count && (!keys || !values))) return BEAM_MAP_UNSUPPORTED;
    if(!count) {
        status=charge(process,1);
        if(status==BEAM_MAP_OK) *result=map_term;
        return status;
    }
    out_count=map.size;
    if(out_count) {
        status=charge(process,beam_work_bulk_units(2*(uint64_t)out_count));
        if(status!=BEAM_MAP_OK) return status;
        memcpy(out_keys,map.keys,out_count*sizeof(Eterm));
        memcpy(out_values,map.values,out_count*sizeof(Eterm));
    }
    for(size_t i=1;i<out_count;++i) {
        Eterm key=out_keys[i],value=out_values[i]; size_t j=i;
        while(j) {
            int order;
            status=compare_keys(process,out_keys[j-1],key,&order);
            if(status!=BEAM_MAP_OK) return status;
            if(order<0) break;
            if(!order) return BEAM_MAP_INVALID;
            out_keys[j]=out_keys[j-1]; out_values[j]=out_values[j-1]; --j;
        }
        out_keys[j]=key; out_values[j]=value;
    }
    for(size_t i=0;i<count;++i) {
        size_t at=0;
        while(at<out_count) {
            int order;
            status=compare_keys(process,out_keys[at],keys[i],&order);
            if(status!=BEAM_MAP_OK) return status;
            if(order>=0) {
                if(!order) { out_values[at]=values[i]; break; }
                break;
            }
            ++at;
        }
        if(at<out_count && out_keys[at]==keys[i]) continue;
        if(at<out_count) {
            int order;
            status=compare_keys(process,out_keys[at],keys[i],&order);
            if(status!=BEAM_MAP_OK) return status;
            if(!order) { out_values[at]=values[i]; continue; }
        }
        if(out_count==BEAM_FLATMAP_MAX_SIZE) return BEAM_MAP_UNSUPPORTED;
        memmove(out_keys+at+1,out_keys+at,(out_count-at)*sizeof(Eterm));
        memmove(out_values+at+1,out_values+at,(out_count-at)*sizeof(Eterm));
        out_keys[at]=keys[i]; out_values[at]=values[i]; ++out_count;
    }
    return commit_map(process,out_keys,out_values,out_count,NIL,0,result);
}

BeamMapStatus beam_map_update_exact_missing(BeamProcess *process,Eterm map_term,const Eterm *keys,
                                        const Eterm *values,size_t count,Eterm *result,Eterm *missing_key)
{
    BeamMapView map,sorted;
    Eterm out_keys[BEAM_FLATMAP_MAX_SIZE],out_values[BEAM_FLATMAP_MAX_SIZE];
    BeamMapStatus status;
    if(!small_map(map_term,&map)) return BEAM_MAP_UNSUPPORTED;
    if(count>BEAM_FLATMAP_MAX_SIZE || (count && (!keys || !values))) return BEAM_MAP_UNSUPPORTED;
    if(map.size) {
        status=charge(process,beam_work_bulk_units(2*(uint64_t)map.size));
        if(status!=BEAM_MAP_OK) return status;
        memcpy(out_keys,map.keys,map.size*sizeof(Eterm));
        memcpy(out_values,map.values,map.size*sizeof(Eterm));
    }
    for(size_t i=1;i<map.size;++i) {
        Eterm key=out_keys[i],value=out_values[i]; size_t j=i;
        while(j) {
            int order;
            status=compare_keys(process,out_keys[j-1],key,&order);
            if(status!=BEAM_MAP_OK) return status;
            if(order<0) break;
            if(!order) return BEAM_MAP_INVALID;
            out_keys[j]=out_keys[j-1]; out_values[j]=out_values[j-1]; --j;
        }
        out_keys[j]=key; out_values[j]=value;
    }
    sorted=(BeamMapView){map.words,out_keys,out_values,map.size};
    for(size_t i=0;i<count;++i) {
        size_t index;
        status=find_key(process,&sorted,keys[i],&index);
        if(status!=BEAM_MAP_OK) {
            if(status==BEAM_MAP_MISSING && missing_key) *missing_key=keys[i];
            return status;
        }
        out_values[index]=values[i];
    }
    int already_sorted=!map.size || !memcmp(out_keys,map.keys,map.size*sizeof(Eterm));
    return commit_map(process,out_keys,out_values,map.size,map.words[2],already_sorted,result);
}

BeamMapStatus beam_map_update_exact(BeamProcess *process,Eterm map_term,const Eterm *keys,
                                const Eterm *values,size_t count,Eterm *result)
{
    return beam_map_update_exact_missing(process,map_term,keys,values,count,result,NULL);
}
