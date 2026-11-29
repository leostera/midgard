/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1999-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Adapted binary allocation/wrap/copy/sweep algorithms. See
 * otp/binary-sources.json and otp/writable-sources.json. No global initialization
 * or magic resources. Pin/sweep deliberately retain capacity until release.
 */
#include "binary_internal.h"
#include "work_budget.h"
#include <stdlib.h>

typedef union {
    struct { BeamAllocDomain *domain; } owner;
    max_align_t alignment;
} BeamBinaryOwner;

size_t beam_binary_allocation_size(size_t bytes)
{
    if(bytes>BEAM_MAX_BINARY_BYTES) return 0;
    return sizeof(BeamBinaryOwner)+offsetof(BeamBinary,orig_bytes)+bytes;
}
BeamBinary *beam_binary_allocate(BeamAllocDomain *domain,size_t bytes)
{
    BeamBinaryOwner *owner;
    BeamBinary *binary;
    void *memory;
    size_t size=beam_binary_allocation_size(bytes);
    if(!size || beam_alloc_domain_allocate(domain,size,&memory)!=BEAM_ALLOC_OK) return NULL;
    owner=memory; owner->owner.domain=domain; binary=(BeamBinary *)(owner+1);
    binary->intern.flags=0; binary->intern.apparent_size=0;
    atomic_init(&binary->intern.refc,1); binary->orig_size=(Sint)bytes;
    return binary;
}
int beam_binary_retain(BeamBinary *binary)
{
    Uint count=atomic_load_explicit(&binary->intern.refc,memory_order_relaxed);
    if(binary->intern.flags) return 0; /* Explicit pin is required before sharing. */
    while(count && count<UINTPTR_MAX) {
        if(atomic_compare_exchange_weak_explicit(&binary->intern.refc,&count,count+1,
                                                memory_order_relaxed,memory_order_relaxed)) return 1;
    }
    return 0;
}
void beam_binary_release(BeamBinary *binary)
{
    Uint count;
    Uint flags=binary->intern.flags;
    if(flags && flags!=BEAM_BINARY_WRITABLE && flags!=(BEAM_BINARY_WRITABLE|BEAM_BINARY_ACTIVE_WRITER)) abort();
    count=atomic_fetch_sub_explicit(&binary->intern.refc,1,memory_order_acq_rel);
    if(!count || (flags && count!=1)) abort();
    if(count==1) {
        BeamBinaryOwner *owner=(BeamBinaryOwner *)((unsigned char *)binary-sizeof(BeamBinaryOwner));
        if(beam_alloc_domain_release(owner->owner.domain,owner)!=BEAM_ALLOC_OK) abort();
    }
}
size_t beam_bitstring_heap_words(size_t bits)
{
    if(bits>8u*(size_t)BEAM_MAX_BINARY_BYTES) return 0;
    return bits<=8*BEAM_ONHEAP_BINARY_LIMIT ? 2+(bits+63)/64 : BEAM_REFC_BITS_WORDS;
}
void beam_sub_bits_init(BeamSubBits *sub,Uint flags,Eterm orig,const void *base,Uint offset,Uint bits)
{
    /* erl_sub_bits_init: low pointer bits are flags; compensate unalignment
     * with the bit offset. Match contexts remain outside this profile. */
    Uint adjustment=(Uint)base&3;
    assert(is_boxed(orig) && (flags==0 || flags==BEAM_SUB_VOLATILE || flags==BEAM_SUB_WRITABLE));
    sub->thing_word=BEAM_HEADER_SUB_BITS;
    sub->start=offset+adjustment*8; sub->end=sub->start+bits;
    sub->base_flags=((Uint)base-adjustment)|flags; sub->orig=orig;
}
static int overhead_fits(const BeamOffHeap *offheap,size_t bytes)
{
    return bytes/sizeof(Eterm)<=UINT64_MAX-offheap->overhead;
}
static void link_ref(BeamOffHeap *offheap,BeamBinRef *ref)
{
    uint64_t words=(Uint)ref->val->orig_size/sizeof(Eterm);
    assert(overhead_fits(offheap,(size_t)ref->val->orig_size));
    ref->next=offheap->first; offheap->first=ref; offheap->overhead+=words;
}
Eterm beam_binary_wrap(BeamOffHeap *offheap,Eterm **heap,BeamBinary *binary,size_t bits,Uint flags)
{
    assert(!binary->intern.flags && atomic_load(&binary->intern.refc)==1);
    assert(bits<=(Uint)binary->orig_size*8 && (flags==0 || flags==TAG_LITERAL_PTR));
    BeamBinRef *ref=(BeamBinRef *)*heap;
    BeamSubBits *sub=(BeamSubBits *)(*heap+BEAM_BIN_REF_WORDS);
    ref->thing_word=BEAM_HEADER_BIN_REF; ref->val=binary;
    beam_sub_bits_init(sub,0,make_boxed((Eterm *)ref)|flags,binary->orig_bytes,0,bits);
    link_ref(offheap,ref); *heap+=BEAM_REFC_BITS_WORDS;
    return make_boxed((Eterm *)sub)|flags;
}
BeamAllocStatus beam_bitstring_build(BeamAllocDomain *domain,BeamOffHeap *offheap,Eterm **heap,
                                const void *bytes,size_t bits,Uint flags,Eterm *out)
{
    size_t words=beam_bitstring_heap_words(bits),size;
    unsigned char *data;
    BeamBinary *binary=NULL;
    Eterm result;
    if(!domain || !offheap || !heap || !*heap || !_is_taggable_pointer(*heap) || !out || !words ||
       (bits && !bytes) || (flags!=0 && flags!=TAG_LITERAL_PTR)) return BEAM_ALLOC_INVALID;
    size=(bits+7)/8; /* bounded above before rounding */
    if(!beam_work_domain_charge(domain,1+beam_work_bulk_units(size))) return BEAM_ALLOC_WORK_LIMIT;
    if(size>BEAM_ONHEAP_BINARY_LIMIT) {
        if(!overhead_fits(offheap,size)) return BEAM_ALLOC_NO_MEMORY;
        binary=beam_binary_allocate(domain,size);
        if(!binary) return BEAM_ALLOC_NO_MEMORY;
        data=binary->orig_bytes;
    } else {
        (*heap)[0]=_make_header(words-1,HEAP_BITS_SUBTAG); (*heap)[1]=bits;
        data=(unsigned char *)(*heap+2);
        memset(data,0,(words-2)*sizeof(Eterm));
    }
    if(size) {
        memcpy(data,bytes,size);
        if(bits&7) data[size-1]&=(unsigned char)(0xffu<<(8-(bits&7)));
    }
    if(binary) result=beam_binary_wrap(offheap,heap,binary,bits,flags);
    else { result=make_boxed(*heap)|flags; *heap+=words; }
    *out=result; return BEAM_ALLOC_OK;
}
void beam_offheap_rollback(BeamOffHeap *offheap,BeamBinRef *stop)
{
    while(offheap->first!=stop) {
        BeamBinRef *ref=offheap->first;
        uint64_t words;
        if(!ref || ref->thing_word!=BEAM_HEADER_BIN_REF) abort();
        words=(Uint)ref->val->orig_size/sizeof(Eterm);
        if(words>offheap->overhead) abort();
        offheap->first=ref->next; offheap->overhead-=words;
        beam_binary_release(ref->val);
    }
}
void beam_offheap_clear(BeamOffHeap *offheap)
{
    beam_offheap_rollback(offheap,NULL);
    assert(offheap->overhead==0);
}
void beam_offheap_sweep(BeamOffHeap *offheap)
{
    /* erl_gc.c:sweep_off_heap's fullsweep. Moved headers transfer their one
     * reference; unforwarded headers are dead. No increment for GC movement. */
    BeamBinRef **previous=&offheap->first,*ref=offheap->first;
    offheap->overhead=0;
    while(ref) {
        if(is_boxed(ref->thing_word)) {
            *previous=ref=(BeamBinRef *)boxed_val(ref->thing_word);
            assert(ref->thing_word==BEAM_HEADER_BIN_REF && !ref->val->intern.flags);
            offheap->overhead+=(Uint)ref->val->orig_size/sizeof(Eterm);
            previous=&ref->next; ref=ref->next;
        } else {
            if(ref->thing_word!=BEAM_HEADER_BIN_REF) abort();
            beam_binary_release(ref->val);
            *previous=ref=ref->next;
        }
    }
}
int beam_bitstring_copy_ref(const BeamSubBits *source,BeamOffHeap *offheap,Eterm **heap,Eterm *out)
{
    const BeamBinRef *from=(const BeamBinRef *)boxed_val(source->orig);
    BeamSubBits *sub=(BeamSubBits *)*heap;
    BeamBinRef *ref=(BeamBinRef *)(*heap+BEAM_SUB_BITS_WORDS);
    assert(source->thing_word==BEAM_HEADER_SUB_BITS && (source->base_flags&3)!=BEAM_SUB_MUTABLE);
    assert(from->thing_word==BEAM_HEADER_BIN_REF && !from->val->intern.flags);
    if(!overhead_fits(offheap,(size_t)from->val->orig_size) || !beam_binary_retain(from->val)) return 0;
    /* copy_struct's paired outer/inner copy, no write to immutable source. */
    *sub=*source; *ref=*from; sub->orig=make_boxed((Eterm *)ref);
    if(source->base_flags&BEAM_SUB_VOLATILE) sub->base_flags=(Uint)from->val->orig_bytes;
    link_ref(offheap,ref); *heap+=BEAM_REFC_BITS_WORDS; *out=make_boxed((Eterm *)sub);
    return 1;
}
static BeamAllocStatus bitstring_build_slice(BeamAllocDomain *domain,BeamOffHeap *offheap,Eterm **heap,
                                           const unsigned char *source,size_t source_bits,
                                           size_t offset,size_t bits,Eterm *out)
{
    size_t words,size,source_bytes; unsigned char *destination; BeamBinary *binary=NULL; Eterm result;
    if(!domain || !offheap || !heap || !*heap || !_is_taggable_pointer(*heap) || !out ||
       (bits && !source) || bits>8u*(size_t)BEAM_MAX_BINARY_BYTES || offset>source_bits ||
       bits>source_bits-offset) return BEAM_ALLOC_INVALID;
    words=beam_bitstring_heap_words(bits); if(!words) return BEAM_ALLOC_LIMIT;
    size=bits/8+(bits%8!=0); source_bytes=source_bits/8+(source_bits%8!=0);
    if(!beam_work_domain_charge(domain,beam_work_bulk_units(size))) return BEAM_ALLOC_WORK_LIMIT;
    if(size>BEAM_ONHEAP_BINARY_LIMIT) {
        if(!overhead_fits(offheap,size)) return BEAM_ALLOC_LIMIT;
        binary=beam_binary_allocate(domain,size);
        if(!binary) {
            BeamAllocStatus failure=beam_alloc_domain_failure(domain);
            return failure==BEAM_ALLOC_LIMIT || failure==BEAM_ALLOC_WORK_LIMIT?failure:BEAM_ALLOC_NO_MEMORY;
        }
        destination=binary->orig_bytes;
    } else {
        (*heap)[0]=_make_header(words-1,HEAP_BITS_SUBTAG); (*heap)[1]=bits;
        destination=(unsigned char *)(*heap+2);
        memset(destination,0,(words-2)*sizeof(Eterm));
    }
    if(size) {
        size_t first=offset/8; unsigned shift=(unsigned)(offset&7);
        if(!shift) memcpy(destination,source+first,size);
        else for(size_t i=0;i<size;++i) {
            size_t index=first+i; unsigned value=(unsigned)source[index]<<shift;
            if(index+1<source_bytes) value|=source[index+1]>>(8-shift);
            destination[i]=(unsigned char)value;
        }
        if(bits&7) destination[size-1]&=(unsigned char)(0xffu<<(8-(bits&7)));
    }
    if(binary) result=beam_binary_wrap(offheap,heap,binary,bits,0);
    else { result=make_boxed(*heap); *heap+=words; }
    *out=result; return BEAM_ALLOC_OK;
}
BeamAllocStatus beam_bitstring_slice(BeamAllocDomain *domain,BeamOffHeap *offheap,Eterm **heap,
                                 const BeamSubBits *source,size_t bits,Eterm *out)
{
    Eterm original; Eterm *original_box; BeamSubBits snapshot;
    if(!source || source->thing_word!=BEAM_HEADER_SUB_BITS || (source->base_flags&3)!=BEAM_SUB_MUTABLE ||
       source->start>source->end || bits>source->end-source->start || !out) return BEAM_ALLOC_INVALID;
    original=source->orig;
    if(!is_boxed(original)) return BEAM_ALLOC_INVALID;
    original_box=boxed_val(original);
    if(*original_box==BEAM_HEADER_BIN_REF) {
        BeamBinRef *ref=(BeamBinRef *)original_box;
        if(!ref->val || ref->val->intern.flags) return BEAM_ALLOC_INVALID;
        snapshot=*source; snapshot.end=snapshot.start+bits; snapshot.base_flags&=~(Uint)3;
        return beam_bitstring_copy_ref(&snapshot,offheap,heap,out)?BEAM_ALLOC_OK:BEAM_ALLOC_LIMIT;
    }
    if((*original_box&_TAG_HEADER_MASK)==HEAP_BITS_SUBTAG) {
        const unsigned char *base=(const unsigned char *)(source->base_flags&~(Uint)3);
        const unsigned char *expected=(const unsigned char *)(original_box+2);
        size_t source_bits=(size_t)original_box[1];
        if(base!=expected || source->end>source_bits) return BEAM_ALLOC_INVALID;
        return bitstring_build_slice(domain,offheap,heap,base,source_bits,source->start,bits,out);
    }
    return BEAM_ALLOC_INVALID;
}
BeamAllocStatus beam_bitstring_tail(BeamAllocDomain *domain,BeamOffHeap *offheap,Eterm **heap,
                                const BeamSubBits *source,Eterm *out)
{
    if(!source || source->start>source->end) return BEAM_ALLOC_INVALID;
    return beam_bitstring_slice(domain,offheap,heap,source,source->end-source->start,out);
}
int beam_bitstring_view(Eterm value,BeamBitstringView *view)
{
    Eterm *pointer;
    if(!view) return 0;
    *view=(BeamBitstringView){0};
    if(!is_boxed(value)) return 0;
    pointer=boxed_val(value);
    if(*pointer==BEAM_HEADER_SUB_BITS) {
        const BeamSubBits *sub=(const BeamSubBits *)pointer;
        if((sub->base_flags&3)==BEAM_SUB_MUTABLE) return 0; /* internal cursor, not a binary value */
        assert(sub->start<=sub->end);
        if(sub->base_flags&BEAM_SUB_VOLATILE) {
            const BeamBinRef *ref=(const BeamBinRef *)boxed_val(sub->orig);
            assert(ref->thing_word==BEAM_HEADER_BIN_REF);
            /* Native volatile lookup without cache mutation: read-only
             * equality/view consumers remain read-only. */
            view->data=ref->val->orig_bytes;
        } else view->data=(const unsigned char *)sub->base_flags;
        view->bit_offset=sub->start; view->bit_size=sub->end-sub->start;
        return 1;
    }
    if((*pointer&_TAG_HEADER_MASK)==HEAP_BITS_SUBTAG) {
        view->data=(const unsigned char *)(pointer+2); view->bit_size=pointer[1]; return 1;
    }
    return 0;
}

int beam_is_binary(Eterm value)
{
    BeamBitstringView view;
    return beam_bitstring_view(value,&view) && !(view.bit_size&7);
}
int beam_bitstring_pin(Eterm value)
{
    BeamBitstringView view; BeamSubBits *sub; BeamBinRef *ref;
    if(!beam_bitstring_view(value,&view)) return 0;
    if(*boxed_val(value)!=BEAM_HEADER_SUB_BITS) return 1;
    sub=(BeamSubBits *)boxed_val(value);
    if(!(sub->base_flags&BEAM_SUB_VOLATILE)) return 1;
    ref=(BeamBinRef *)boxed_val(sub->orig);
    if(ref->val->intern.flags) {
        if(atomic_load(&ref->val->intern.refc)!=1) abort();
        ref->val->intern.flags=0;
    }
    sub->base_flags=(Uint)ref->val->orig_bytes;
    return 1;
}

void beam_writable_sweep(BeamOffHeap *writable,BeamOffHeap *normal)
{
    BeamBinRef **link=&writable->first,*ref=writable->first;
    writable->overhead=0;
    while(ref) {
        if(!is_boxed(ref->thing_word)) {
            BeamBinRef *next=ref->next;
            if(ref->thing_word!=BEAM_HEADER_BIN_REF) abort();
            beam_binary_release(ref->val); *link=ref=next; continue;
        }
        *link=ref=(BeamBinRef *)boxed_val(ref->thing_word);
        if(ref->thing_word!=BEAM_HEADER_BIN_REF) abort();
        if(ref->val->intern.flags) {
            if(!(ref->val->intern.flags&BEAM_BINARY_WRITABLE) || atomic_load(&ref->val->intern.refc)!=1) abort();
            ref->val->intern.flags&=~BEAM_BINARY_ACTIVE_WRITER;
            writable->overhead+=(Uint)ref->val->orig_size/sizeof(Eterm);
            link=&ref->next; ref=ref->next;
        } else {
            BeamBinRef *next=ref->next;
            link_ref(normal,ref); *link=ref=next;
        }
    }
}
