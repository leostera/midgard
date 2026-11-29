/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "beam_program_internal.h"
#include "alloc_internal.h"
#include "utf8.h"
#include "work_budget.h"
#include <stdlib.h>
int beam_pfail(BeamBeamProgram *p,BeamBeamStatus status)
{
    if(p->error.status==BEAM_BEAM_OK) p->error.status=status;
    return 0;
}
void *beam_palloc(BeamBeamProgram *p,size_t count,size_t size)
{
    size_t bytes; void *memory;
    BeamPrepBlock *block;
    if(!count || !size || !beam_size_mul(count,size,&bytes) ||
       !beam_size_add(bytes,sizeof(*block),&bytes) || bytes>BEAM_BEAM_MAX_BYTES-p->bytes) {
        beam_pfail(p,BEAM_BEAM_LIMIT); return NULL;
    }
    /* Reserve the eventual single teardown walk incrementally: each new block
     * and optional name contributes constant cleanup work. Recharging the whole
     * existing prefix on every allocation made preparation quadratic. */
    if(!beam_work_domain_charge(p->domain,28)) {
        beam_pfail(p,BEAM_BEAM_LIMIT); return NULL;
    }
    if(beam_alloc_domain_allocate(p->domain,bytes,&memory)!=BEAM_ALLOC_OK) {
        beam_pfail(p,BEAM_BEAM_NO_MEMORY); return NULL;
    }
    block=memory; block->link.previous=NULL; block->link.next=p->blocks; block->link.bytes=bytes;
    if(p->blocks) p->blocks->link.previous=block;
    p->blocks=block; p->bytes+=bytes; ++p->block_count;
    memset(block+1,0,bytes-sizeof(*block)); return block+1;
}
void beam_pfree(BeamBeamProgram *p,void *pointer)
{
    BeamPrepBlock *block;
    if(!p || !pointer) return;
    block=(BeamPrepBlock *)pointer-1;
    if(block->link.previous) block->link.previous->link.next=block->link.next;
    else { if(p->blocks!=block) abort(); p->blocks=block->link.next; }
    if(block->link.next) block->link.next->link.previous=block->link.previous;
    if(p->bytes<block->link.bytes || !p->block_count) abort();
    p->bytes-=block->link.bytes; --p->block_count;
    if(beam_alloc_domain_release_owned(p->domain,block)!=BEAM_ALLOC_OK) abort();
}
int beam_program_allocate_op_block(BeamBeamProgram *p,BeamBeamOp **free_ops)
{
    size_t capacity=p->op_block_capacity? p->op_block_capacity*2 : 32,bytes,ops_bytes;
    BeamOpBlock *block;
    if(!p || !free_ops) return 0;
    if(capacity>4096) capacity=4096;
    if(capacity<p->op_block_capacity || !beam_size_mul(capacity,sizeof(*block->ops),&ops_bytes) ||
       !beam_size_add(offsetof(BeamOpBlock,ops),ops_bytes,&bytes)) return beam_pfail(p,BEAM_BEAM_LIMIT);
    block=beam_palloc(p,1,bytes); if(!block) return 0;
    block->next=p->op_blocks; block->capacity=capacity; p->op_blocks=block; p->op_block_capacity=capacity;
    for(size_t i=0;i<capacity;++i) block->ops[i].next=i+1<capacity?&block->ops[i+1]:NULL;
    *free_ops=block->ops;
    return 1;
}
void beam_program_discard_ops(BeamBeamProgram *p,int discard_chain)
{
    if(!p) return;
    if(discard_chain) for(BeamBeamOp *op=p->ops;op;op=op->next)
        if(op->a && op->a!=op->def_args) { beam_pfree(p,op->a); op->a=op->def_args; }
    while(p->op_blocks) {
        BeamOpBlock *block=p->op_blocks; p->op_blocks=block->next; beam_pfree(p,block);
    }
    p->ops=p->free_ops=NULL;
}
int beam_pname(BeamBeamProgram *p,BeamBeamBytes name,Eterm *destination)
{
    BeamNamePatch *patch;
    if(!beam_utf8_atom_validate(name.data,name.size)) return beam_pfail(p,BEAM_BEAM_BAD_FORMAT);
    if(p->atom_lookup) {
        if(beam_atoms_transaction_find(p->atom_lookup,name.data,name.size,destination)!=BEAM_ATOM_OK)
            return beam_pfail(p,BEAM_BEAM_BAD_FORMAT);
        return 1;
    }
    if(!p->name_blocks || p->name_blocks->used==p->name_blocks->capacity) {
        size_t capacity=p->name_block_capacity? p->name_block_capacity*2 : 32,patch_bytes,bytes;
        if(capacity>1024) capacity=1024;
        if(capacity<p->name_block_capacity ||
           !beam_size_mul(capacity,sizeof(BeamNamePatch),&patch_bytes) ||
           !beam_size_add(offsetof(BeamNameBlock,patches),patch_bytes,&bytes)) return beam_pfail(p,BEAM_BEAM_LIMIT);
        BeamNameBlock *block=beam_palloc(p,1,bytes); if(!block) return 0;
        block->next=p->name_blocks; block->capacity=capacity;
        p->name_blocks=block; p->name_block_capacity=capacity;
    }
    patch=&p->name_blocks->patches[p->name_blocks->used++];
    patch->name=name; patch->destination=destination; *destination=THE_NON_VALUE;
    patch->next=p->names; p->names=patch; ++p->name_count; return 1;
}
void beam_program_discard_names(BeamBeamProgram *p)
{
    if(!p) return;
    while(p->name_blocks) {
        BeamNameBlock *block=p->name_blocks; p->name_blocks=block->next; beam_pfree(p,block);
    }
    p->names=NULL; p->name_count=0;
}
void beam_beam_program_destroy(BeamBeamProgram *p)
{
    BeamAllocDomain *domain;
    if(!p) return;
    domain=p->domain;
    beam_offheap_clear(&p->off_heap);
    while(p->blocks) {
        BeamPrepBlock *block=p->blocks; p->blocks=block->link.next;
        if(beam_alloc_domain_release_owned(domain,block)!=BEAM_ALLOC_OK) abort();
        assert(p->block_count); --p->block_count;
    }
    beam_beam_image_destroy(p->image);
    beam_atoms_abort(p->transaction);
    if(p->retained && beam_atoms_release(p->atoms)!=BEAM_ATOM_OK) abort();
    if(beam_alloc_domain_release(domain,p)!=BEAM_ALLOC_OK) abort();
}
static BeamBeamStatus begin(BeamAllocDomain *domain,BeamAtomTable *atoms,const void *bytes,size_t size,
                          BeamBeamProgram **out,BeamBeamError *error,int executable,int bind_atoms)
{
    BeamBeamProgram *p;
    const BeamBeamImageInfo *info;
    BeamBeamStatus status;
    BeamAtomStatus ast;
    BeamBeamBytes *names;
    Eterm *terms;
    BeamNamePatch *patch;
    BeamBeamOp *op;
    size_t i;
    void *memory;
    if(error) *error=(BeamBeamError){BEAM_BEAM_INVALID_ARGUMENT,0,"arguments"};
    if(!out) return BEAM_BEAM_INVALID_ARGUMENT;
    *out=NULL;
    if(!domain || !atoms || !bytes || !size) return BEAM_BEAM_INVALID_ARGUMENT;
    if(beam_alloc_domain_allocate(domain,sizeof(*p),&memory)!=BEAM_ALLOC_OK) {
        if(error) *error=(BeamBeamError){BEAM_BEAM_NO_MEMORY,0,"control"};
        return BEAM_BEAM_NO_MEMORY;
    }
    p=memory; memset(p,0,sizeof(*p)); p->domain=domain; p->atoms=atoms;
    p->error.stage="image";
    status=beam_beam_image_create(domain,bytes,size,&p->image);
    if(status!=BEAM_BEAM_OK) { beam_pfail(p,status); goto fail; }
    info=beam_beam_image_info(p->image);
    p->error.stage="atom plan";
    p->file_atoms=beam_palloc(p,(size_t)info->atom_count+1,sizeof(Eterm));
    if(!p->file_atoms) goto fail;
    p->file_atoms[0]=NIL;
    for(i=1;i<=info->atom_count;++i) {
        BeamBeamBytes name;
        if(beam_beam_image_atom(p->image,(uint32_t)i,&name)!=BEAM_BEAM_OK) abort();
        if(!beam_pname(p,name,&p->file_atoms[i])) goto fail;
    }
    if(bind_atoms) {
        if(!beam_pliterals(p) || !beam_pmetadata(p) || !beam_pdecode(p)) goto fail;
        if(executable && !beam_pmodule_info(p)) goto fail;
    } else if(!beam_pliterals(p) || !beam_pmodule_info(p)) goto fail;
    p->error.stage="atom admission";
    ast=beam_atoms_retain(atoms);
    if(ast!=BEAM_ATOM_OK) { beam_pfail(p,BEAM_BEAM_LIMIT); goto fail; }
    p->retained=1;
    if(bind_atoms) {
        names=beam_palloc(p,p->name_count,sizeof(*names));
        terms=beam_palloc(p,p->name_count,sizeof(*terms));
        if(!names || !terms) goto fail;
        i=0;
        for(patch=p->names;patch;patch=patch->next) names[i++]=patch->name;
        ast=beam_atoms_prepare_names(atoms,names,p->name_count,terms,&p->transaction);
        if(ast!=BEAM_ATOM_OK) {
            beam_pfail(p,ast==BEAM_ATOM_NO_MEMORY ? BEAM_BEAM_NO_MEMORY : ast==BEAM_ATOM_LIMIT ? BEAM_BEAM_LIMIT : BEAM_BEAM_BAD_FORMAT);
            goto fail;
        }
        /* Provisional atom identities are usable only inside this unpublished
         * transaction. Code transformation/linking may still fail and abort it. */
        i=0;
        for(patch=p->names;patch;patch=patch->next) *patch->destination=terms[i++];
        beam_program_discard_names(p);
        for(op=p->ops;op;op=op->next) for(i=0;i<op->arity;++i)
            if(op->a[i].type==TAG_a) op->a[i].val=(Sint)p->file_atoms[op->a[i].val];
        for(i=0;i<p->lambda_count;++i) p->lambdas[i].function=p->file_atoms[p->lambdas[i].function];
        beam_pbind_records(p);
        if(!beam_pvalidate_maps(p,NULL)) goto fail;
    }
    *out=p;
    if(error) *error=(BeamBeamError){BEAM_BEAM_OK,0,bind_atoms?"decoded; not executable":"decoded; atoms staged"};
    return BEAM_BEAM_OK;
fail:
    if(p->error.status==BEAM_BEAM_OK) abort();
    status=p->error.status; if(error) *error=p->error;
    beam_beam_program_destroy(p); return status;
}
BeamBeamStatus beam_program_begin(BeamAllocDomain *domain,BeamAtomTable *atoms,const void *bytes,size_t size,
                              BeamBeamProgram **out,BeamBeamError *error)
{
    return begin(domain,atoms,bytes,size,out,error,1,1);
}
BeamBeamStatus beam_program_begin_staged(BeamAllocDomain *domain,BeamAtomTable *atoms,const void *bytes,size_t size,
                                     BeamBeamProgram **out,BeamBeamError *error)
{
    return begin(domain,atoms,bytes,size,out,error,1,0);
}
BeamBeamStatus beam_program_prepare_staged(BeamBeamProgram *p)
{
    if(!p || !p->atom_lookup) return BEAM_BEAM_INVALID_ARGUMENT;
    p->error.stage="metadata";
    if(!beam_pmetadata(p)) return p->error.status;
    return BEAM_BEAM_OK;
}
BeamBeamStatus beam_program_decode_staged(BeamBeamProgram *p)
{
    BeamBeamOp *op; size_t i;
    if(!p || !p->atom_lookup) return BEAM_BEAM_INVALID_ARGUMENT;
    p->error.stage="code decode";
    if(!beam_pdecode(p)) return p->error.status;
    for(op=p->ops;op;op=op->next) for(i=0;i<op->arity;++i)
        if(op->a[i].type==TAG_a) op->a[i].val=(Sint)p->file_atoms[op->a[i].val];
    for(i=0;i<p->lambda_count;++i) p->lambdas[i].function=p->file_atoms[p->lambdas[i].function];
    beam_pbind_records(p);
    if(!beam_pvalidate_maps(p,NULL)) return p->error.status;
    p->atom_lookup=NULL;
    return BEAM_BEAM_OK;
}
typedef struct {
    BeamBeamProgram *const *programs;
    size_t count,module;
    BeamNamePatch *patch;
} AtomPatchStream;
static int atom_patch_next(void *context,size_t index,BeamBeamBytes *name,Eterm **destination)
{
    AtomPatchStream *stream=context;
    (void)index;
    while(stream->module<stream->count && !stream->patch) {
        ++stream->module;
        if(stream->module<stream->count) stream->patch=stream->programs[stream->module]->names;
    }
    if(stream->module>=stream->count) return 0;
    *name=stream->patch->name; *destination=stream->patch->destination;
    stream->patch=stream->patch->next;
    return 1;
}
BeamBeamStatus beam_program_bind_batch(BeamBeamProgram *const *programs,size_t count)
{
    BeamBeamProgram *first;
    BeamAtomTransaction *transaction=NULL; BeamAtomStatus status;
    AtomPatchStream stream; size_t total=0,i;
    if(!programs || !count || !programs[0]) return BEAM_BEAM_INVALID_ARGUMENT;
    first=programs[0];
    for(i=0;i<count;++i) {
        BeamBeamProgram *p=programs[i];
        if(!p || p->atoms!=first->atoms || p->transaction || !p->retained) return BEAM_BEAM_INVALID_ARGUMENT;
        if(!beam_size_add(total,p->name_count,&total)) {
            beam_pfail(first,BEAM_BEAM_LIMIT);
            return BEAM_BEAM_LIMIT;
        }
    }
    stream=(AtomPatchStream){programs,count,0,programs[0]->names};
    status=beam_atoms_prepare_names_stream(first->atoms,total,atom_patch_next,&stream,&transaction);
    if(status!=BEAM_ATOM_OK) {
        first->error.stage="atom batch admission";
        beam_pfail(first,status==BEAM_ATOM_NO_MEMORY?BEAM_BEAM_NO_MEMORY:
            status==BEAM_ATOM_LIMIT?BEAM_BEAM_LIMIT:BEAM_BEAM_BAD_FORMAT);
        return first->error.status;
    }
    first->transaction=transaction;
    for(i=0;i<count;++i) {
        programs[i]->atom_lookup=transaction;
        beam_program_discard_names(programs[i]);
    }
    return BEAM_BEAM_OK;
}
void beam_program_commit(BeamBeamProgram *p)
{
    if(p->transaction) { beam_atoms_commit(p->transaction); p->transaction=NULL; }
}
BeamBeamStatus beam_beam_program_prepare(BeamAllocDomain *domain,BeamAtomTable *atoms,const void *bytes,size_t size,
                                     BeamBeamProgram **out,BeamBeamError *error)
{
    BeamBeamStatus status=begin(domain,atoms,bytes,size,out,error,0,1);
    if(status==BEAM_BEAM_OK) beam_program_commit(*out);
    return status;
}
const BeamBeamOp *beam_beam_program_ops(const BeamBeamProgram *p) { return p ? p->ops : NULL; }
const BeamBeamImage *beam_beam_program_image(const BeamBeamProgram *p) { return p ? p->image : NULL; }
size_t beam_beam_program_literal_count(const BeamBeamProgram *p) { return p ? p->literal_count : 0; }
size_t beam_beam_program_dynamic_literal_count(const BeamBeamProgram *p) { return p ? p->dynamic_count : 0; }
size_t beam_beam_program_lambda_count(const BeamBeamProgram *p) { return p ? p->lambda_count : 0; }
int beam_beam_program_type_fallback(const BeamBeamProgram *p) { return p ? p->type_fallback : 0; }
BeamBeamStatus beam_beam_program_literal(const BeamBeamProgram *p,const BeamAtomTable *owner,Sint index,Eterm *out)
{
    BeamDynamicLiteral *literal;
    if(!out) return BEAM_BEAM_INVALID_ARGUMENT;
    *out=THE_NON_VALUE;
    if(!p || !owner || p->atoms!=owner) return BEAM_BEAM_INVALID_ARGUMENT;
    if(index>=0) {
        if((Uint)index>=p->literal_count) return BEAM_BEAM_NOT_FOUND;
        *out=p->literals[index]; return BEAM_BEAM_OK;
    }
    for(literal=p->dynamic;literal;literal=literal->next) if(literal->index==index) {
        *out=literal->value; return BEAM_BEAM_OK;
    }
    return BEAM_BEAM_NOT_FOUND;
}
BeamBeamStatus beam_beam_program_lambda(const BeamBeamProgram *p,const BeamAtomTable *owner,size_t i,BeamBeamLambda *out)
{
    if(!out) return BEAM_BEAM_INVALID_ARGUMENT;
    *out=(BeamBeamLambda){0};
    if(!p || !owner || p->atoms!=owner) return BEAM_BEAM_INVALID_ARGUMENT;
    if(i>=p->lambda_count) return BEAM_BEAM_NOT_FOUND;
    *out=p->lambdas[i]; return BEAM_BEAM_OK;
}
BeamBeamStatus beam_beam_program_type(const BeamBeamProgram *p,size_t i,BeamBeamType *out)
{
    if(!out) return BEAM_BEAM_INVALID_ARGUMENT;
    *out=(BeamBeamType){0};
    if(!p) return BEAM_BEAM_INVALID_ARGUMENT;
    if(i>=p->type_count) return BEAM_BEAM_NOT_FOUND;
    *out=p->types[i]; return BEAM_BEAM_OK;
}
