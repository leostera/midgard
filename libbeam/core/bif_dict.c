/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1997-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native process-dictionary buckets, with fallible publish-last mutation,
 * general Erlang term keys (structural exact equality), and fixed buckets.
 */
#include "process_internal.h"
#include "alloc_internal.h"
#include "reference.h"
#include "term_compare.h"
#include "work_budget_internal.h"
static Eterm memory_failure(BeamProcess *p);
static int charge(BeamProcess *p,Uint work)
{
    if(!beam_work_domain_charge(p->entry_module->space->domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
    p->last_native_cost+=work; return 1;
}
static int begin(BeamProcess *p)
{
    p->last_native_cost=0;
    return charge(p,1);
}
static Uint mix_hash(Uint a,Uint b)
{ return (a*UINT64_C(0x9e3779b97f4a7c15))^b^(b>>16); }
/* Content-only shallow hash invariant across GC and consistent with exact
 * structural equality (`beam_term_equal`). Atoms and smalls keep their direct
 * bucket index so `i_get_hash` fast-path assertions remain valid. */
static Uint term_hash_shallow(Eterm key,unsigned depth)
{
    if(is_small(key)) return (Uint)key>>_TAG_IMMED1_SIZE;
    if(is_atom(key)) return atom_val(key);
    if(is_immed(key)) return mix_hash(key,0x1u);
    if(is_list(key)) {
        Uint h=0x2u;
        if(depth<2) h=mix_hash(h,term_hash_shallow(CAR(list_val(key)),depth+1));
        return h;
    }
    if(is_boxed(key)) {
        const Eterm *words=boxed_val(key);
        Uint header=*words,subtag=header&_TAG_HEADER_MASK;
        switch(subtag) {
        case ARITYVAL_SUBTAG: {
            Uint arity=arityval(header),h=mix_hash(0x3u,arity);
            if(depth<2) {
                Uint limit=arity<4?arity:4;
                for(Uint i=1;i<=limit;++i) h=mix_hash(h,term_hash_shallow(words[i],depth+1));
            }
            return h;
        }
        case RECORD_SUBTAG: return mix_hash(0x4u,header);
        case HEAP_BITS_SUBTAG:case SUB_BITS_SUBTAG: {
            BeamBitstringView v;
            if(!beam_bitstring_view(key,&v)) return 0x5u;
            Uint h=mix_hash(0x5u,v.bit_size);
            size_t bytes=v.bit_size/8,sample=bytes<8?bytes:8;
            for(size_t i=0;i<sample;++i) {
                size_t bit=v.bit_offset+i*8;
                unsigned char b;
                if((bit&7)==0) b=v.data[bit/8];
                else {
                    unsigned shift=(unsigned)(bit&7);
                    b=(unsigned char)((v.data[bit/8]<<shift)|(v.data[bit/8+1]>>(8-shift)));
                }
                h=mix_hash(h,b);
            }
            return h;
        }
        case POS_BIG_SUBTAG:case NEG_BIG_SUBTAG: return mix_hash(0x6u,header^words[1]);
        case FLOAT_SUBTAG: return mix_hash(0x7u,words[1]);
        case REF_SUBTAG: {
            const BeamOrdinaryRef *r=beam_reference(key);
            return r?mix_hash(0x8u,(Uint)r->num[0]^((Uint)r->num[1]<<11)^((Uint)r->num[2]<<22)):0x8u;
        }
        case MAP_SUBTAG: return mix_hash(0x9u,header);
        case FUN_SUBTAG: return mix_hash(0xau,header);
        default: return mix_hash(0xbu,subtag);
        }
    }
    return 0;
}
static unsigned index_of(Eterm key)
{ return (unsigned)(term_hash_shallow(key,0)&(BEAM_PD_SLOTS-1)); }
static int keys_equal(BeamProcess *p,Eterm a,Eterm b,int *equal)
{
    if(a==b) { *equal=1; return 1; }
    if(is_immed(a) || is_immed(b)) { *equal=0; return 1; }
    BeamAllocDomain *domain=p->entry_module->space->domain;
    BeamWorkBudget *work=domain->work;
    uint64_t before=work?work->remaining:0;
    BeamAllocStatus status=beam_term_equal(domain,a,b,equal);
    if(work && before>=work->remaining) p->last_native_cost+=before-work->remaining;
    if(status==BEAM_ALLOC_OK) return 1;
    BeamAllocStatus failure=beam_alloc_domain_failure(domain);
    if(failure==BEAM_ALLOC_OK) failure=status;
    p->status=failure==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
        failure==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:
        failure==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_REFUSED;
    return 0;
}
/* Return a stable bucket's direct pair slot or a collision cons's CAR slot.
 * Any heap slot must be recomputed after collection. Never return a borrowed
 * slot across a fallible reserve or silently turn resource denial into absence. */
static int find(BeamProcess *p,BeamProcDict *dict,Eterm key,Eterm **found)
{
    *found=NULL; if(!dict) return 1;
    Eterm *slot=&dict->data[index_of(key)],bucket=*slot;
    if(is_tuple(bucket)) {
        int equal=0;
        if(!charge(p,1) || !keys_equal(p,tuple_val(bucket)[1],key,&equal)) return 0;
        if(equal) *found=slot;
    } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
        int equal=0;
        if(!charge(p,1)) return 0;
        Eterm *cell=list_val(tail); ASSERT(is_tuple(CAR(cell)));
        if(!keys_equal(p,tuple_val(CAR(cell))[1],key,&equal)) return 0;
        if(equal) { *found=cell; break; }
    }
    return 1;
}
Eterm beam_bif_get_0(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)args; (void)pc; p->last_native_cost=0;
    if(!charge(p,1)) return THE_NON_VALUE;
    BeamProcDict *dict=p->dictionary; if(!dict || !dict->numElements) return NIL;
    size_t count=0;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) {
            if(!charge(p,1)) return THE_NON_VALUE;
            if(count==SIZE_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
            ++count;
        } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            if(!charge(p,1)) return THE_NON_VALUE;
            if(count==SIZE_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
            ++count;
        }
    }
    size_t words,need,construction;
    if(count!=dict->numElements || !beam_size_mul(count,2,&words) ||
       !beam_size_mul(count,2,&construction) || construction>UINT_MAX ||
       !beam_size_add(words,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!charge(p,(Uint)construction)) return THE_NON_VALUE;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    dict=p->dictionary; Eterm result=NIL;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) {
            result=CONS(p->htop,bucket,result); p->htop+=2;
        } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            result=CONS(p->htop,CAR(list_val(tail)),result); p->htop+=2;
        }
    }
    return result;
}
Eterm beam_bif_erase_0(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)args; (void)pc; p->last_native_cost=0;
    if(!charge(p,1)) return THE_NON_VALUE;
    BeamProcDict *dict=p->dictionary;
    if(!dict || !dict->numElements) return NIL;
    size_t count=0;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) {
            if(!charge(p,1)) return THE_NON_VALUE;
            if(count==SIZE_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
            ++count;
        } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            if(!charge(p,1)) return THE_NON_VALUE;
            if(count==SIZE_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
            ++count;
        }
    }
    size_t words,need,construction;
    if(count!=dict->numElements || !beam_size_mul(count,2,&words) ||
       !beam_size_mul(count,2,&construction) || construction>UINT_MAX ||
       !beam_size_add(words,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    if(!charge(p,(Uint)construction)) return THE_NON_VALUE;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) return memory_failure(p);
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    dict=p->dictionary; Eterm result=NIL;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) { result=CONS(p->htop,bucket,result); p->htop+=2; }
        else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            result=CONS(p->htop,CAR(list_val(tail)),result); p->htop+=2;
        }
    }
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) dict->data[i]=NIL;
    dict->numElements=0; return result;
}
Eterm beam_bif_get_keys_0(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)args; (void)pc; p->last_native_cost=0;
    if(!charge(p,1)) return THE_NON_VALUE;
    BeamProcDict *dict=p->dictionary; if(!dict || !dict->numElements) return NIL;
    size_t count=0;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) { if(!charge(p,1)) return THE_NON_VALUE; ++count; }
        else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            if(!charge(p,1)) return THE_NON_VALUE; ++count;
        }
    }
    size_t words,need,construction;
    if(count!=dict->numElements || !beam_size_mul(count,2,&words) ||
       !beam_size_mul(count,2,&construction) || construction>UINT_MAX ||
       !beam_size_add(words,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!charge(p,(Uint)construction)) return THE_NON_VALUE;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    dict=p->dictionary; Eterm result=NIL;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) {
            result=CONS(p->htop,tuple_val(bucket)[1],result); p->htop+=2;
        } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            result=CONS(p->htop,tuple_val(CAR(list_val(tail)))[1],result); p->htop+=2;
        }
    }
    return result;
}
static int key_value_matches(BeamProcess *p,Eterm pair,Eterm value,int *matches)
{
    if(!charge(p,1)) return 0;
    assert(p->work_active);
    uint64_t before=p->work_active->remaining;
    BeamAllocStatus status=beam_term_equal(p->entry_module->space->domain,tuple_val(pair)[2],value,matches);
    uint64_t after=p->work_active->remaining;
    if(before>=after) p->last_native_cost+=before-after;
    if(status==BEAM_ALLOC_OK) return 1;
    p->status=status==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
        status==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:
        status==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_REFUSED;
    return 0;
}
static int get_keys_match_count(BeamProcess *p,Eterm value,size_t *count)
{
    *count=0; BeamProcDict *dict=p->dictionary; if(!dict) return 1;
    for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) {
            int matches;
            if(!key_value_matches(p,bucket,value,&matches)) return 0;
            if(matches) { if(*count==SIZE_MAX) { p->status=BEAM_PROCESS_LIMIT; return 0; } ++*count; }
        } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            int matches;
            if(!key_value_matches(p,CAR(list_val(tail)),value,&matches)) return 0;
            if(matches) { if(*count==SIZE_MAX) { p->status=BEAM_PROCESS_LIMIT; return 0; } ++*count; }
        }
    }
    return 1;
}
Eterm beam_bif_get_keys_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!charge(p,1)) return THE_NON_VALUE;
    size_t count,words,need,construction;
    if(!get_keys_match_count(p,args[0],&count)) return THE_NON_VALUE;
    if(!count) return NIL;
    if(!beam_size_mul(count,2,&words) || !beam_size_mul(count,2,&construction) ||
       construction>UINT_MAX || !beam_size_add(words,p->heap_reserved,&need)) {
        p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE;
    }
    if(!charge(p,(Uint)construction)) return THE_NON_VALUE;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm result=NIL; BeamProcDict *dict=p->dictionary;
    if(dict) for(unsigned i=0;i<BEAM_PD_SLOTS;++i) {
        Eterm bucket=dict->data[i];
        if(is_tuple(bucket)) {
            int matches;
            if(!key_value_matches(p,bucket,args[0],&matches)) return THE_NON_VALUE;
            if(matches) { result=CONS(p->htop,tuple_val(bucket)[1],result); p->htop+=2; }
        } else for(Eterm tail=bucket;is_list(tail);tail=CDR(list_val(tail))) {
            Eterm pair=CAR(list_val(tail)); int matches;
            if(!key_value_matches(p,pair,args[0],&matches)) return THE_NON_VALUE;
            if(matches) { result=CONS(p->htop,tuple_val(pair)[1],result); p->htop+=2; }
        }
    }
    return result;
}
Eterm beam_bif_get_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm *found; (void)pc;
    if(!begin(p) || !find(p,p->dictionary,args[0],&found)) return THE_NON_VALUE;
    return found?tuple_val(*found)[2]:am_undefined;
}
static Eterm memory_failure(BeamProcess *p)
{
    BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
    p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
    return THE_NON_VALUE;
}
Eterm beam_bif_put_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm key=args[0],*found; BeamProcDict *dict=p->dictionary,*staged=NULL;
    BeamAllocDomain *domain=p->entry_module->space->domain; (void)pc;
    if(!begin(p) || !find(p,dict,key,&found)) return THE_NON_VALUE;
    /* Native immediate replacement cannot introduce a younger heap pointer. */
    if(found && is_immed(args[1])) {
        Eterm *pair=tuple_val(*found),old=pair[2]; pair[2]=args[1]; return old;
    }
    Eterm bucket=dict?dict->data[index_of(key)]:NIL;
    size_t words=found?3:is_nil(bucket)?3:is_tuple(bucket)?7:5,need;
    if(!beam_size_add(words,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!charge(p,(Uint)words+BEAM_PD_SLOTS+4)) return THE_NON_VALUE;
    if(!dict) {
        void *memory;
        if(beam_alloc_domain_allocate(domain,sizeof(*dict),&memory)!=BEAM_ALLOC_OK) return memory_failure(p);
        staged=dict=memory; dict->sizeMask=2*BEAM_PD_SLOTS-1; dict->usedSlots=dict->arraySize=BEAM_PD_SLOTS;
        dict->splitPosition=0; dict->numElements=0;
        for(unsigned i=0;i<BEAM_PD_SLOTS;++i) dict->data[i]=NIL;
    }
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        if(staged) beam_release(domain,staged);
        return memory_failure(p);
    }
    if(collections!=p->collections) p->last_native_cost+=p->last_gc_cost;
    /* Args are process registers, reloaded after GC. No mutation precedes the
     * second lookup, which may still run out of work. Staged arrays are all NIL. */
    key=args[0];
    if(!find(p,dict,key,&found)) { if(staged) beam_release(domain,staged); return THE_NON_VALUE; }
    Eterm old=found?tuple_val(*found)[2]:am_undefined,*hp=p->htop;
    Eterm pair=TUPLE2(hp,key,args[1]); hp+=3;
    Eterm *slot=&dict->data[index_of(key)]; bucket=*slot;
    if(found) *found=pair;
    else {
        if(is_nil(bucket)) *slot=pair;
        else if(is_tuple(bucket)) {
            Eterm tail=CONS(hp,bucket,NIL); hp+=2; *slot=CONS(hp,pair,tail); hp+=2;
        } else { *slot=CONS(hp,pair,bucket); hp+=2; }
        ++dict->numElements;
    }
    p->htop=hp; p->dictionary=dict; return old;
}
Eterm beam_bif_erase_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm key=args[0]; (void)pc;
    if(!begin(p)) return THE_NON_VALUE;
    BeamProcDict *dict=p->dictionary; if(!dict) return am_undefined;
    Eterm *slot=&dict->data[index_of(key)],bucket=*slot;
    if(is_tuple(bucket)) {
        int equal=0;
        if(!charge(p,1)) return THE_NON_VALUE;
        Eterm *pair=tuple_val(bucket);
        if(!keys_equal(p,pair[1],key,&equal)) return THE_NON_VALUE;
        if(!equal) return am_undefined;
        Eterm old=pair[2]; *slot=NIL; --dict->numElements; return old;
    }
    for(Eterm *link=slot;is_list(*link);link=&CDR(list_val(*link))) {
        int equal=0;
        if(!charge(p,1)) return THE_NON_VALUE;
        Eterm *cell=list_val(*link),*pair=tuple_val(CAR(cell));
        if(!keys_equal(p,pair[1],key,&equal)) return THE_NON_VALUE;
        if(equal) {
            Eterm old=pair[2]; *link=CDR(cell); --dict->numElements;
            if(is_list(*slot) && is_nil(CDR(list_val(*slot)))) *slot=CAR(list_val(*slot));
            return old;
        }
    }
    return am_undefined;
}
