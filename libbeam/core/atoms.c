/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2025. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *     http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/* atom.c hashpjw + hash.h Fibonacci mapping + hash.c separate chaining/rehash.
 * Explicit owner, fallible transactional growth and binding leases are libbeam
 * adaptations. Not the global atom table, and not a parallel mock identity map.
 */
#include "atoms.h"
#include "alloc_internal.h"
#include "utf8.h"
#include <stdlib.h>
#include "beam_atoms_generated.inc"

typedef struct AtomEntry {
    struct AtomEntry *next, *pending;
    Uint hash;
    size_t index, length;
    unsigned char name[];
} AtomEntry;
struct BeamAtomTable {
    BeamAllocDomain *owner;
    size_t count, limit, capacity, slots, borrowers;
    AtomEntry **index, **bucket;
    BeamAtomTransaction *transaction;
};
struct BeamAtomTransaction {
    BeamAtomTable *table;
    AtomEntry *pending, **stage, **index, **buckets;
    size_t added, capacity, slots, stage_slots;
};
struct BeamAtomBinding {
    BeamAtomTable *table;
    size_t count;
    Eterm terms[];
};
typedef BeamAtomNameReader NameSource;
static void release_owned(BeamAllocDomain *owner, void *p)
{
    if (p && beam_alloc_domain_release_owned(owner,p)!=BEAM_ALLOC_OK) abort();
}
static void *allocate(BeamAtomTable *table, size_t count, size_t width)
{
    size_t size;
    void *result;
    if (!beam_size_mul(count, width, &size) || !size ||
        beam_alloc_domain_allocate(table->owner, size, &result) != BEAM_ALLOC_OK) return NULL;
    memset(result, 0, size);
    return result;
}
/* The original hash algorithm, including R16 Latin-1 compatibility. */
static Uint atom_hash(const unsigned char *p, size_t len)
{
    Uint h = 0, g;
    unsigned char v;
    while (len--) {
        v = *p++;
        if (len && (v & 0xFE) == 0xC2 && (*p & 0xC0) == 0x80) {
            v = (unsigned char)((v << 6) | (*p & 0x3F));
            p++; len--;
        }
        h = (h << 4) + v;
        if ((g = h & UINT32_C(0xf0000000))) { h ^= g >> 24; h ^= g; }
    }
    return h;
}
static size_t slot(size_t slots, Uint hash)
{
    unsigned shift = 64;
    size_t n = slots;
    /* Power-of-two buckets, Fibonacci mapping from upstream hash_get_slot. */
    assert(slots >= 2 && !(slots & (slots - 1)));
    while (n > 1) { --shift; n >>= 1; }
    hash ^= hash >> shift;
    return (UINT64_C(11400714819323198485) * hash) >> shift;
}
static AtomEntry *find(AtomEntry **buckets, size_t slots, BeamBeamBytes name, Uint hash)
{
    AtomEntry *p;
    if (!slots) return NULL;
    for (p = buckets[slot(slots, hash)]; p; p = p->next)
        if (p->hash == hash && p->length == name.size &&
            (!name.size || !memcmp(p->name, name.data, name.size))) return p;
    return NULL;
}
size_t beam_atoms_predefined_count(void)
{
    return sizeof(beam_predefined_names) / sizeof(beam_predefined_names[0]) - 1;
}
static int predefined(void *unused,size_t i,BeamBeamBytes *name,Eterm **destination)
{
    (void)unused; *name=(BeamBeamBytes){(const unsigned char *)beam_predefined_names[i],strlen(beam_predefined_names[i])};
    *destination=NULL; return 1;
}
static int from_image(void *image,size_t i,BeamBeamBytes *name,Eterm **destination)
{
    *destination=NULL; return beam_beam_image_atom(image,(uint32_t)i+1,name)==BEAM_BEAM_OK;
}
static int one_name(void *name,size_t i,BeamBeamBytes *result,Eterm **destination)
{
    (void)i; *result=*(const BeamBeamBytes *)name; *destination=NULL; return 1;
}
/* All fallible work is staged. Existing hash chains/count/index/backing remain
 * untouched until every new name and any replacement metadata are allocated.
 * Thus a failed binding cannot leak atom identities or capacity into its owner.
 */
static BeamAtomStatus prepare_batch(BeamAtomTable *t,size_t count,NameSource source,
                                  void *context,Eterm *terms,BeamAtomTransaction **out)
{
    BeamAtomTransaction *tx;
    AtomEntry *pending = NULL, **stage = NULL, **new_index = NULL, **new_buckets = NULL;
    size_t stage_slots = 8, added = 0, capacity = t->capacity, slots = t->slots;
    size_t i, bound = count < t->limit - t->count ? count : t->limit - t->count;
    BeamAtomStatus status = BEAM_ATOM_NO_MEMORY;
    *out = NULL;
    if (t->transaction) return BEAM_ATOM_BUSY;
    tx = allocate(t, 1, sizeof(*tx));
    if (!tx) return BEAM_ATOM_NO_MEMORY;
    tx->table = t;
    while (stage_slots < bound) {
        if (stage_slots > SIZE_MAX / 2 / sizeof(*stage)) { status = BEAM_ATOM_LIMIT; goto fail; }
        stage_slots *= 2;
    }
    for (i = 0; i < count; ++i) {
        BeamBeamBytes name; Eterm *destination=NULL;
        AtomEntry *entry;
        if(!source(context,i,&name,&destination)) { status=BEAM_ATOM_INVALID; goto fail; }
        Uint hash;
        size_t bytes;
        if (!beam_utf8_atom_validate(name.data, name.size)) { status = BEAM_ATOM_BAD_UTF8; goto fail; }
        hash = atom_hash(name.data, name.size);
        entry = find(t->bucket, t->slots, name, hash);
        if (!entry && stage) entry = find(stage, stage_slots, name, hash);
        if (!entry) {
            if (added == t->limit - t->count) { status = BEAM_ATOM_LIMIT; goto fail; }
            if (!stage && !(stage = allocate(t, stage_slots, sizeof(*stage)))) goto fail;
            if (!beam_size_add(sizeof(*entry), name.size, &bytes)) { status = BEAM_ATOM_LIMIT; goto fail; }
            entry = allocate(t, 1, bytes);
            if (!entry) goto fail;
            entry->index = t->count + added++;
            entry->hash = hash; entry->length = name.size;
            if (name.size) memcpy(entry->name, name.data, name.size);
            entry->pending = pending; pending = entry;
            entry->next = stage[slot(stage_slots, hash)];
            stage[slot(stage_slots, hash)] = entry;
        }
        if (terms) terms[i] = make_atom(entry->index);
        if(destination) *destination=make_atom(entry->index);
    }
    if (!added) goto prepared;
    if (!capacity) capacity = 8;
    while (capacity < t->count + added) {
        if (capacity > SIZE_MAX / 2 / sizeof(*new_index)) { status = BEAM_ATOM_LIMIT; goto fail; }
        capacity *= 2;
    }
    if (capacity != t->capacity) {
        new_index = allocate(t, capacity, sizeof(*new_index));
        if (!new_index) goto fail;
        if (t->count) memcpy(new_index, t->index, t->count * sizeof(*new_index));
    }
    if (!slots) slots = 8;
    /* Upstream's 160% growth threshold; no shrinking while identities are live. */
    while (t->count + added > slots * 8 / 5) {
        if (slots > SIZE_MAX / 2 / sizeof(*new_buckets)) { status = BEAM_ATOM_LIMIT; goto fail; }
        slots *= 2;
    }
    if (slots != t->slots) {
        new_buckets = allocate(t, slots, sizeof(*new_buckets));
        if (!new_buckets) goto fail;
    }
prepared:
    tx->pending=pending; tx->stage=stage; tx->index=new_index; tx->buckets=new_buckets;
    tx->capacity=capacity; tx->slots=slots; tx->stage_slots=stage_slots; tx->added=added;
    t->transaction=tx; *out=tx;
    return BEAM_ATOM_OK;
fail:
    release_owned(t->owner, new_buckets);
    release_owned(t->owner, new_index);
    while (pending) {
        AtomEntry *next = pending->pending;
        release_owned(t->owner, pending); pending = next;
    }
    release_owned(t->owner, stage);
    release_owned(t->owner, tx);
    return status;
}
void beam_atoms_abort(BeamAtomTransaction *tx)
{
    BeamAtomTable *t;
    if (!tx) return;
    t=tx->table;
    if (t->transaction!=tx) abort();
    release_owned(t->owner,tx->buckets); release_owned(t->owner,tx->index);
    while (tx->pending) {
        AtomEntry *e=tx->pending; tx->pending=e->pending; release_owned(t->owner,e);
    }
    release_owned(t->owner,tx->stage); t->transaction=NULL; release_owned(t->owner,tx);
}
void beam_atoms_commit(BeamAtomTransaction *tx)
{
    BeamAtomTable *t=tx->table;
    size_t i;
    if (t->transaction!=tx) abort();
    if (tx->index) {
        AtomEntry **old=t->index; t->index=tx->index; t->capacity=tx->capacity;
        release_owned(t->owner,old);
    }
    while (tx->pending) {
        AtomEntry *e=tx->pending; tx->pending=e->pending; e->pending=NULL;
        t->index[e->index]=e;
        if (!tx->buckets) {
            size_t ix=slot(t->slots,e->hash); e->next=t->bucket[ix]; t->bucket[ix]=e;
        }
    }
    t->count+=tx->added;
    if (tx->buckets) {
        for (i=0;i<t->count;++i) {
            AtomEntry *e=t->index[i]; size_t ix=slot(tx->slots,e->hash);
            e->next=tx->buckets[ix]; tx->buckets[ix]=e;
        }
        release_owned(t->owner,t->bucket); t->bucket=tx->buckets; t->slots=tx->slots;
    }
    release_owned(t->owner,tx->stage); t->transaction=NULL; release_owned(t->owner,tx);
}
static BeamAtomStatus intern_batch(BeamAtomTable *t,size_t count,NameSource source,void *context,Eterm *terms)
{
    BeamAtomTransaction *tx;
    BeamAtomStatus status=prepare_batch(t,count,source,context,terms,&tx);
    if (status==BEAM_ATOM_OK) beam_atoms_commit(tx);
    return status;
}
BeamAtomStatus beam_atoms_transaction_find(const BeamAtomTransaction *tx,const void *data,size_t size,Eterm *out)
{
    BeamBeamBytes name={data,size}; AtomEntry *entry;
    if(!out) return BEAM_ATOM_INVALID;
    *out=THE_NON_VALUE;
    if(!tx || (!data && size) || !beam_utf8_atom_validate(data,size)) return BEAM_ATOM_INVALID;
    entry=find(tx->table->bucket,tx->table->slots,name,atom_hash(data,size));
    if(!entry && tx->stage) entry=find(tx->stage,tx->stage_slots,name,atom_hash(data,size));
    if(!entry) return BEAM_ATOM_NOT_FOUND;
    *out=make_atom(entry->index); return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atoms_transaction_name(const BeamAtomTransaction *tx,Eterm term,BeamBeamBytes *out)
{
    AtomEntry *e;
    if (!out) return BEAM_ATOM_INVALID;
    *out=(BeamBeamBytes){0};
    if (!tx || !is_atom(term)) return BEAM_ATOM_INVALID;
    if (atom_val(term)<tx->table->count) return beam_atoms_name(tx->table,term,out);
    for (e=tx->pending;e;e=e->pending) if (e->index==atom_val(term)) {
        *out=(BeamBeamBytes){e->name,e->length}; return BEAM_ATOM_OK;
    }
    return BEAM_ATOM_NOT_FOUND;
}
BeamAtomStatus beam_atoms_create(BeamAllocDomain *domain, size_t limit, BeamAtomTable **out)
{
    BeamAtomTable *t;
    void *memory;
    BeamAtomStatus status;
    if (!out) return BEAM_ATOM_INVALID;
    *out = NULL;
    if (!domain || limit < beam_atoms_predefined_count() || limit > (UINTPTR_MAX >> _TAG_IMMED2_SIZE) ||
        limit > SIZE_MAX / sizeof(AtomEntry *)) return BEAM_ATOM_INVALID;
    if (beam_alloc_domain_allocate(domain, sizeof(*t), &memory) != BEAM_ALLOC_OK) return BEAM_ATOM_NO_MEMORY;
    t = memory; memset(t, 0, sizeof(*t)); t->owner = domain; t->limit = limit;
    status = intern_batch(t, beam_atoms_predefined_count(), predefined, NULL, NULL);
    if (status != BEAM_ATOM_OK) { beam_atoms_destroy(t); return status; }
    if (t->count != beam_atoms_predefined_count()) abort();
    *out = t;
    return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atoms_destroy(BeamAtomTable *t)
{
    size_t i;
    if (!t) return BEAM_ATOM_INVALID;
    if (t->borrowers || t->transaction) return BEAM_ATOM_BUSY;
    for (i = t->count; i; --i) release_owned(t->owner, t->index[i - 1]);
    release_owned(t->owner, t->index);
    release_owned(t->owner, t->bucket);
    release_owned(t->owner, t);
    return BEAM_ATOM_OK;
}
size_t beam_atoms_count(const BeamAtomTable *t) { return t ? t->count : 0; }
BeamAtomStatus beam_atoms_intern(BeamAtomTable *t, const void *data, size_t size, Eterm *out)
{
    BeamBeamBytes name = {data, size};
    Eterm term;
    BeamAtomStatus status;
    if (!out) return BEAM_ATOM_INVALID;
    *out = THE_NON_VALUE;
    if (!t || (!data && size)) return BEAM_ATOM_INVALID;
    status = intern_batch(t, 1, one_name, &name, &term);
    if (status == BEAM_ATOM_OK) *out = term;
    return status;
}
static int name_array(void *context,size_t i,BeamBeamBytes *name,Eterm **destination)
{
    *name=((const BeamBeamBytes *)context)[i]; *destination=NULL; return 1;
}
BeamAtomStatus beam_atoms_prepare_names(BeamAtomTable *t,const BeamBeamBytes *names,size_t count,Eterm *terms,BeamAtomTransaction **out)
{
    if (!out) return BEAM_ATOM_INVALID;
    *out=NULL;
    if (!t || (count && (!names || !terms))) return BEAM_ATOM_INVALID;
    return prepare_batch(t,count,name_array,(void *)names,terms,out);
}
BeamAtomStatus beam_atoms_prepare_names_stream(BeamAtomTable *t,size_t count,BeamAtomNameReader source,
                                           void *context,BeamAtomTransaction **out)
{
    if(!out) return BEAM_ATOM_INVALID;
    *out=NULL;
    if(!t || (count && !source)) return BEAM_ATOM_INVALID;
    return prepare_batch(t,count,source,context,NULL,out);
}
BeamAtomStatus beam_atoms_intern_names(BeamAtomTable *t, const BeamBeamBytes *names, size_t count, Eterm *out)
{
    if (!t || (count && (!names || !out))) return BEAM_ATOM_INVALID;
    return intern_batch(t,count,name_array,(void *)names,out);
}
BeamAtomStatus beam_atoms_find(const BeamAtomTable *t, const void *data, size_t size, Eterm *out)
{
    BeamBeamBytes name = {data, size};
    AtomEntry *entry;
    if (!out) return BEAM_ATOM_INVALID;
    *out = THE_NON_VALUE;
    if (!t || (!data && size)) return BEAM_ATOM_INVALID;
    if (!beam_utf8_atom_validate(data, size)) return BEAM_ATOM_BAD_UTF8;
    entry = find(t->bucket, t->slots, name, atom_hash(data, size));
    if (!entry) return BEAM_ATOM_NOT_FOUND;
    *out = make_atom(entry->index);
    return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atoms_name(const BeamAtomTable *t, Eterm term, BeamBeamBytes *out)
{
    AtomEntry *entry;
    if (!out) return BEAM_ATOM_INVALID;
    *out = (BeamBeamBytes){0};
    if (!t || !is_atom(term)) return BEAM_ATOM_INVALID;
    if (atom_val(term) >= t->count) return BEAM_ATOM_NOT_FOUND;
    entry = t->index[atom_val(term)];
    *out = (BeamBeamBytes){entry->name, entry->length};
    return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atoms_hash(const BeamAtomTable *t,Eterm term,uint32_t *out)
{
    if(!out || !t || !is_atom(term)) return BEAM_ATOM_INVALID;
    if(atom_val(term)>=t->count) return BEAM_ATOM_NOT_FOUND;
    *out=(uint32_t)t->index[atom_val(term)]->hash; return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atoms_retain(BeamAtomTable *t)
{
    if (!t) return BEAM_ATOM_INVALID;
    if (t->borrowers == SIZE_MAX) return BEAM_ATOM_LIMIT;
    ++t->borrowers; return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atoms_release(BeamAtomTable *t)
{
    if (!t || !t->borrowers) return BEAM_ATOM_INVALID;
    --t->borrowers; return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atom_binding_create(BeamAtomTable *t, const BeamBeamImage *image, BeamAtomBinding **out)
{
    const BeamBeamImageInfo *info = beam_beam_image_info(image);
    BeamAtomBinding *binding;
    BeamAtomStatus status;
    size_t bytes;
    if (!out) return BEAM_ATOM_INVALID;
    *out = NULL;
    if (!t || !info) return BEAM_ATOM_INVALID;
    if (t->borrowers == SIZE_MAX || !beam_size_mul((size_t)info->atom_count + 1, sizeof(Eterm), &bytes) ||
        !beam_size_add(sizeof(*binding), bytes, &bytes)) return BEAM_ATOM_LIMIT;
    binding = allocate(t, 1, bytes);
    if (!binding) return BEAM_ATOM_NO_MEMORY;
    binding->table = t; binding->count = (size_t)info->atom_count + 1; binding->terms[0] = NIL;
    status = intern_batch(t,info->atom_count,from_image,(void *)image,binding->terms+1);
    if (status != BEAM_ATOM_OK) { release_owned(t->owner, binding); return status; }
    ++t->borrowers; /* limit checked before transaction; serialized caller */
    *out = binding;
    return BEAM_ATOM_OK;
}
BeamAtomStatus beam_atom_binding_get(const BeamAtomBinding *binding, const BeamAtomTable *owner,
                                 size_t index, Eterm *out)
{
    if (!out) return BEAM_ATOM_INVALID;
    *out = THE_NON_VALUE;
    if (!binding || !owner || binding->table != owner) return BEAM_ATOM_INVALID;
    if (index >= binding->count) return BEAM_ATOM_NOT_FOUND;
    *out = binding->terms[index];
    return BEAM_ATOM_OK;
}
void beam_atom_binding_destroy(BeamAtomBinding *binding)
{
    BeamAtomTable *t;
    if (!binding) return;
    t = binding->table;
    release_owned(t->owner, binding);
    if (beam_atoms_release(t) != BEAM_ATOM_OK) abort();
}
