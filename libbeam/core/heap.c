/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Full-copy collector adapted from erl_gc.h move_cons/move_boxed and erl_gc.c
 * sweep. Explicit heap/stack/X/result/exception roots replace global Process
 * machinery. Immutable and process-owned writable binary references join
 * tuple/list/big/float, small flatmap layouts and closed local/external funs.
 * No generational collector or HAMT nodes.
 */
#include "process_internal.h"
#include "binary_match.h"
#include "binary_internal.h"
#include "flatmap.h"
#include "reference.h"
#define MAX_HEAP_WORDS (64u*1024u*1024u/sizeof(Eterm))
static size_t boxed_words(const Eterm *pointer)
{
    Eterm header=*pointer;
    size_t arity=(size_t)(header>>_HEADER_ARITY_OFFS);
    ASSERT(is_header(header));
    switch(header&_HEADER_SUBTAG_MASK) {
    case ARITYVAL_SUBTAG:return arity?arity+1:2; /* owned empty-tuple read-ahead */
    case RECORD_SUBTAG:return arity+1; /* definition pointer and field values */
    case POS_BIG_SUBTAG:case NEG_BIG_SUBTAG:case FLOAT_SUBTAG:case HEAP_BITS_SUBTAG:return arity+1;
    case BIN_REF_SUBTAG:ASSERT(header==BEAM_HEADER_BIN_REF); return BEAM_BIN_REF_WORDS;
    case SUB_BITS_SUBTAG:ASSERT(header==BEAM_HEADER_SUB_BITS); return BEAM_SUB_BITS_WORDS;
    case MAP_SUBTAG:return beam_map_object_words(pointer);
    case REF_SUBTAG:(void)beam_reference(make_boxed(pointer)); return BEAM_REF_WORDS;
    case FUN_SUBTAG:return BEAM_FUN_WORDS+beam_fun_free(beam_fun(make_boxed(pointer)));
    default:abort(); /* internal invariant: these representations are not admitted */
    }
}
static void move_root(BeamProcess *p,Eterm *root,Eterm **top)
{
    Eterm term=*root,*ptr,*dst=*top;
    size_t words;
    if(is_boxed(term) && is_literal_ptr(term) && (*boxed_val(term)&_TAG_HEADER_MASK)==FUN_SUBTAG) {
        const BeamFun *fun=beam_fun(term);
        if(beam_fun_free(fun)) abort(); /* only closed literal funs are admitted */
        if(beam_fun_is_external(fun)) beam_fun_mark_export(p,fun->entry.exp);
        else beam_fun_mark(p,fun->entry.fun);
    }
    if(is_boxed(term) && !is_literal_ptr(term)) {
        ptr=boxed_val(term);
        if(!is_header(*ptr)) { *root=*ptr; return; }
        words=boxed_words(ptr);
        memcpy(dst,ptr,words*sizeof(Eterm));
        *root=make_boxed(dst); *ptr=*root; *top+=words;
    } else if(is_list(term) && !is_literal_ptr(term)) {
        ptr=list_val(term);
        if(is_non_value(ptr[0])) { *root=ptr[1]; return; }
        dst[0]=ptr[0]; dst[1]=ptr[1]; *root=make_list(dst);
        ptr[0]=THE_NON_VALUE; ptr[1]=*root; *top+=2;
    }
}
static uint64_t binary_words(const BeamProcess *p)
{
    if(p->writable.overhead>UINT64_MAX-p->off_heap.overhead) abort();
    return p->off_heap.overhead+p->writable.overhead;
}
int beam_process_collect_live(BeamProcess *p,size_t need,size_t live)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm *heap,*top,*scan,*stop,*old=p->heap;
    size_t stack=(size_t)(p->hend-p->stop),used=(size_t)(p->htop-p->heap),size,i;
    void *memory;
    if(need<p->heap_reserved) need=p->heap_reserved;
    if(live>MAX_REG || !beam_size_add(used,stack,&size) || !beam_size_add(size,need,&size) ||
       !beam_size_add(size,S_RESERVED,&size) || size>MAX_HEAP_WORDS) return 0;
    if(size<16) size=16;
    if(size<=MAX_HEAP_WORDS/2) size*=2;
    /* Precharge all roots/copy/sweep and worst-case code-mark searches before
     * forwarding. No work-budget check may fail inside the collector commit. */
    uint64_t leases=0;
    for(BeamFunLease *lease=p->fun_leases;lease;lease=lease->next) {
        if(!beam_work_domain_charge(domain,1)) return 0;
        ++leases;
    }
    // Includes the full-width binary-vheap rounding/growth bound, plus roots,
    // full copy/sweep and conservative per-lease code-mark searches.
    size_t dict_roots=p->dictionary?p->dictionary->usedSlots:0;
    uint64_t factor=used+live+2*stack+9+dict_roots;
    uint64_t work=MAX_REG+2*used+2*stack+BEAM_BINARY_VHEAP_NEXT_MAX_WORK+1+dict_roots;
    if(leases && factor>(UINT64_MAX-work)/leases) return 0;
    work+=factor*leases;
    if(!beam_work_domain_charge(domain,work)) return 0;
    if(beam_alloc_domain_allocate(domain,size*sizeof(Eterm),&memory)!=BEAM_ALLOC_OK) return 0;
    heap=top=memory; stop=heap+size-stack;
    memcpy(stop,p->stop,stack*sizeof(Eterm));
    /* Commit: tospace capacity bounds all unique live objects by the old used
     * heap. No allocation/failure follows the first forwarding write. */
    beam_fun_marks_clear(p);
    for(i=0;i<live;++i) move_root(p,&p->reg[i],&top);
    for(i=live;i<MAX_REG;++i) p->reg[i]=NIL;
    move_root(p,&p->fvalue,&top); move_root(p,&p->exception_value,&top);
    move_root(p,&p->ftrace,&top);
    move_root(p,&p->construction_root,&top);
    move_root(p,&p->native_time_root,&top);
    move_root(p,&p->caught_trace,&top);
    move_root(p,&p->receive_root,&top);
    for(i=0;i<dict_roots;++i) move_root(p,&p->dictionary->data[i],&top);
    for(i=0;i<stack;++i) move_root(p,&stop[i],&top); /* CP words are primary headers */
    scan=heap;
    while(scan<top) {
        Eterm value=*scan;
        if(is_header(value)) {
            if(is_arity_value(value)) scan+=(value>>_HEADER_ARITY_OFFS)?1:2;
            else if((value&_HEADER_SUBTAG_MASK)==RECORD_SUBTAG) ++scan;
            else if((value&_HEADER_SUBTAG_MASK)==MAP_SUBTAG) { (void)beam_map_object_words(scan); scan+=beam_map_object_child_offset(scan); }
            else if((value&_TAG_HEADER_MASK)==FUN_SUBTAG) {
                const BeamFun *fun=beam_fun(make_boxed(scan));
                if(beam_fun_is_external(fun)) beam_fun_mark_export(p,fun->entry.exp);
                else beam_fun_mark(p,fun->entry.fun);
                scan+=BEAM_FUN_WORDS; /* the following environment words are roots */
            }
            else {
                if(value==BEAM_HEADER_SUB_BITS) {
                    BeamSubBits *sub=(BeamSubBits *)scan;
                    int matching=beam_is_match_context(sub);
                    move_root(p,&sub->orig,&top);
                    Eterm *orig=boxed_val(sub->orig);
                    if(matching && (*orig&_TAG_HEADER_MASK)==HEAP_BITS_SUBTAG)
                        sub->base_flags=(Uint)(orig+2)|BEAM_SUB_MUTABLE;
                    else {
                        ASSERT(*orig==BEAM_HEADER_BIN_REF);
                        if(matching) sub->base_flags=(Uint)((BeamBinRef *)orig)->val->orig_bytes|BEAM_SUB_MUTABLE;
                    }
                }
                scan+=boxed_words(scan);
            }
        } else { move_root(p,scan,&top); ++scan; }
    }
    Uint code_cost=beam_fun_mark_code(p);
    beam_fun_sweep(p);
    beam_offheap_sweep(&p->off_heap);
    beam_writable_sweep(&p->writable,&p->off_heap);
    p->bin_vheap_sz=beam_binary_vheap_next(binary_words(p),p->bin_vheap_sz);
    ASSERT(top<=stop && (size_t)(stop-top)>=need+S_RESERVED);
    p->heap=heap; p->htop=top; p->stop=stop; p->hend=heap+size;
    p->last_gc_cost=1+(Uint)(top-heap)/16+code_cost; ++p->collections;
    beam_release(domain,old); return 1;
}
int beam_heap_reserve(BeamProcess *p,size_t need,size_t live)
{
    if(need>MAX_HEAP_WORDS) return 0;
    return (size_t)(p->stop-p->htop)>=need+S_RESERVED || beam_process_collect_live(p,need,live);
}
int beam_heap_reserve_binary(BeamProcess *p,size_t need,size_t incoming_bytes,size_t live)
{
    if(need>MAX_HEAP_WORDS || live>MAX_REG) return 0;
    if(beam_binary_vheap_pressure(binary_words(p),incoming_bytes/sizeof(Eterm),p->bin_vheap_sz))
        return beam_process_collect_live(p,need,live);
    return beam_heap_reserve(p,need,live);
}
int beam_process_has_other_reference(const BeamProcess *p,Eterm value,const Eterm *except)
{
    const Eterm *scan; size_t i;
    if(!beam_work_domain_charge(p->entry_module->space->domain,
        MAX_REG+(size_t)(p->hend-p->stop)+(size_t)(p->htop-p->heap)+(p->dictionary?p->dictionary->usedSlots:0))) return 1;
    for(i=0;i<MAX_REG;++i) if(&p->reg[i]!=except && p->reg[i]==value) return 1;
    if(p->dictionary) for(i=0;i<p->dictionary->usedSlots;++i) if(p->dictionary->data[i]==value) return 1;
    for(scan=p->stop;scan<p->hend;++scan) if(scan!=except && *scan==value) return 1;
    if(p->fvalue==value || p->exception_value==value || p->construction_root==value || p->native_time_root==value || p->ftrace==value || p->caught_trace==value || p->receive_root==value) return 1;
    /* Scan stored terms, not arbitrary payload words: a float/bignum/binary
     * containing the pointer's bits is not an alias. Keep the object-family
     * list explicit so adding a new GC representation cannot hide its roots. */
    scan=p->heap;
    while(scan<p->htop) {
        if(!is_header(*scan)) { if(*scan++==value) return 1; continue; }
        switch(*scan&_HEADER_SUBTAG_MASK) {
        case ARITYVAL_SUBTAG:scan+=arityval(*scan)?1:2; break;
        case RECORD_SUBTAG:++scan; break; /* trace definition and values */
        case SUB_BITS_SUBTAG:
            if(((const BeamSubBits *)scan)->orig==value) return 1;
            scan+=boxed_words(scan); break;
        case MAP_SUBTAG:(void)beam_map_object_words(scan); scan+=beam_map_object_child_offset(scan); break;
        case FUN_SUBTAG:(void)beam_fun(make_boxed(scan)); scan+=BEAM_FUN_WORDS; break;
        case POS_BIG_SUBTAG:case NEG_BIG_SUBTAG:case FLOAT_SUBTAG:
        case HEAP_BITS_SUBTAG:case BIN_REF_SUBTAG:case REF_SUBTAG:
            scan+=boxed_words(scan); break;
        default:abort();
        }
    }
    return 0;
}
/* size_object/copy_struct style nonrecursive traversal for passive literal
 * metadata copied into a process. It never installs forwarding words in shared
 * immutable literals. Scratch is fallible and physically freed before return. */
int beam_flat_size(BeamAllocDomain *domain,Eterm term,size_t *out)
{
    Eterm local[64],*todo=local;
    size_t count=1,capacity=64,total=0;
    int ok=0;
    todo[0]=term;
    while(count) {
        if(!beam_work_domain_charge(domain,1)) goto done;
        Eterm value=todo[--count],*children=NULL;
        size_t n=0,words=0;
        if(is_list(value)) { children=list_val(value); n=words=2; }
        else if(is_boxed(value)) {
            Eterm *p=boxed_val(value); words=boxed_words(p);
            if(is_arity_value(*p) || (*p&_HEADER_SUBTAG_MASK)==RECORD_SUBTAG) {
                n=(size_t)(*p>>_HEADER_ARITY_OFFS); children=p+1;
            }
            else if((*p&_HEADER_SUBTAG_MASK)==MAP_SUBTAG) {
                n=beam_map_object_child_count(p); children=p+beam_map_object_child_offset(p);
            }
            else if((*p&_TAG_HEADER_MASK)==FUN_SUBTAG) { n=beam_fun_free(beam_fun(value)); children=p+BEAM_FUN_WORDS; }
            else if(*p==BEAM_HEADER_SUB_BITS) words=BEAM_REFC_BITS_WORDS;
            else if(*p==BEAM_HEADER_BIN_REF) goto done; /* not a user term */
        } else if(!is_immed(value)) goto done;
        if(words>MAX_HEAP_WORDS-total) goto done;
        total+=words;
        if(n>capacity-count) {
            Eterm *next; void *memory; size_t new_capacity=capacity;
            while(new_capacity<count+n) { if(new_capacity>MAX_HEAP_WORDS/2) goto done; new_capacity*=2; }
            if(beam_alloc_domain_allocate(domain,new_capacity*sizeof(Eterm),&memory)!=BEAM_ALLOC_OK) goto done;
            next=memory; memcpy(next,todo,count*sizeof(Eterm));
            if(todo!=local) beam_release(domain,todo);
            todo=next; capacity=new_capacity;
        }
        if(n) {
            if(!beam_work_domain_charge(domain,beam_work_bulk_units(n))) goto done;
            memcpy(todo+count,children,n*sizeof(Eterm)); count+=n;
        }
    }
    *out=total; ok=1;
done:
    if(todo!=local) beam_release(domain,todo);
    return ok;
}
static int copy_root(Eterm *root,Eterm **top,BeamOffHeap *offheap)
{
    Eterm *src,*dst=*top; size_t words;
    if(is_boxed(*root)) {
        src=boxed_val(*root);
        if(*src==BEAM_HEADER_SUB_BITS) return beam_bitstring_copy_ref((const BeamSubBits *)src,offheap,top,root);
        words=boxed_words(src); *root=make_boxed(dst);
    } else if(is_list(*root)) { src=list_val(*root); words=2; *root=make_list(dst); }
    else return 1;
    memcpy(dst,src,words*sizeof(Eterm)); *top+=words; return 1;
}
Eterm beam_copy_flat(Eterm value,Eterm **top,BeamOffHeap *offheap)
{
    Eterm *begin=*top,*scan=begin;
    BeamBinRef *checkpoint=offheap->first;
    if(!copy_root(&value,top,offheap)) goto fail;
    while(scan<*top) {
        if(is_header(*scan)) {
            if(is_arity_value(*scan)) scan+=(*scan>>_HEADER_ARITY_OFFS)?1:2;
            else if((*scan&_HEADER_SUBTAG_MASK)==RECORD_SUBTAG) ++scan;
            else if((*scan&_HEADER_SUBTAG_MASK)==MAP_SUBTAG) { (void)beam_map_object_words(scan); scan+=beam_map_object_child_offset(scan); }
            else if((*scan&_TAG_HEADER_MASK)==FUN_SUBTAG) { (void)beam_fun(make_boxed(scan)); scan+=BEAM_FUN_WORDS; }
            else scan+=boxed_words(scan); /* SubBits and BinRef already paired */
        } else {
            if(!copy_root(scan,top,offheap)) goto fail;
            ++scan;
        }
    }
    return value;
fail:
    beam_offheap_rollback(offheap,checkpoint); *top=begin; return THE_NON_VALUE;
}
