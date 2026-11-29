/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "alloc_internal.h"
#include "work_budget_internal.h"
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Owned fallible backing, not a term format or malloc/RSS carrier estimate.
 * Preserve unknown-pointer checking: release scans owned nodes before reading
 * their header. Every simultaneously retained block counts through physical free. */
union BeamBlock {
    struct { BeamBlock *next,*prev; size_t charge; } info;
    max_align_t alignment;
};
static void *system_allocate(void *context,size_t size)
{ (void)context; return malloc(size); }
static void system_release(void *context,void *allocation)
{ (void)context; free(allocation); }
static BeamAllocStatus failed(BeamAllocDomain *domain,BeamAllocStatus status)
{
    if(domain->failure!=BEAM_ALLOC_OK) return domain->failure;
    domain->failure=status; return status;
}
BeamAllocStatus beam_alloc_domain_create(const BeamSystemAllocator *allocator,BeamAllocDomain **out)
{
    const BeamSystemAllocator defaults={NULL,system_allocate,system_release};
    BeamAllocDomain *domain;
    if(!out) return BEAM_ALLOC_INVALID;
    *out=NULL; if(!allocator) allocator=&defaults;
    if(!allocator->allocate || !allocator->release) return BEAM_ALLOC_INVALID;
    domain=allocator->allocate(allocator->context,sizeof(*domain));
    if(!domain) return BEAM_ALLOC_NO_MEMORY;
    memset(domain,0,sizeof(*domain)); domain->system=*allocator; domain->limit=SIZE_MAX;
    *out=domain; return BEAM_ALLOC_OK;
}
BeamAllocStatus beam_alloc_scope_init(BeamAllocDomain *parent,BeamAllocDomain *scope,size_t limit)
{
    if(!parent || !scope || parent==scope || !limit || !parent->system.allocate || scope->system.allocate)
        return BEAM_ALLOC_INVALID;
    if(parent->children==SIZE_MAX) return BEAM_ALLOC_LIMIT;
    memset(scope,0,sizeof(*scope));
    scope->system=parent->system; scope->parent=parent; scope->limit=limit;
    ++parent->children; return BEAM_ALLOC_OK;
}
BeamAllocStatus beam_alloc_domain_allocate(BeamAllocDomain *domain,size_t size,void **out)
{
    BeamBlock *block; size_t charge;
    if(!out) return BEAM_ALLOC_INVALID;
    *out=NULL; if(!domain || !size || !domain->system.allocate) return BEAM_ALLOC_INVALID;
    if(size>SIZE_MAX-sizeof(*block)) return failed(domain,domain->parent?BEAM_ALLOC_LIMIT:BEAM_ALLOC_NO_MEMORY);
    charge=sizeof(*block)+size;
    if(charge>domain->limit-domain->current) return failed(domain,BEAM_ALLOC_LIMIT);
    if(!beam_work_domain_charge(domain,1+size/128+(size%128!=0))) return BEAM_ALLOC_WORK_LIMIT;
    block=domain->system.allocate(domain->system.context,charge);
    if(!block) return failed(domain,BEAM_ALLOC_NO_MEMORY);
    block->info.next=domain->blocks; block->info.prev=NULL; block->info.charge=charge;
    if(domain->blocks) domain->blocks->info.prev=block;
    domain->blocks=block;
    assert(domain->block_count<SIZE_MAX); ++domain->block_count;
    domain->current+=charge; if(domain->current>domain->peak) domain->peak=domain->current;
    *out=block+1; return BEAM_ALLOC_OK;
}
static BeamAllocStatus release_block(BeamAllocDomain *domain,BeamBlock *block)
{
    size_t charge=block->info.charge;
    if(!charge || charge>domain->current) return BEAM_ALLOC_INVALID;
    if(block->info.prev) block->info.prev->info.next=block->info.next;
    else domain->blocks=block->info.next;
    if(block->info.next) block->info.next->info.prev=block->info.prev;
    domain->system.release(domain->system.context,block);
    assert(domain->block_count); --domain->block_count; domain->current-=charge;
    return BEAM_ALLOC_OK;
}
BeamAllocStatus beam_alloc_domain_release_owned(BeamAllocDomain *domain,void *allocation)
{
    if(!domain || !allocation) return BEAM_ALLOC_INVALID;
    return release_block(domain,(BeamBlock *)allocation-1);
}
BeamAllocStatus beam_alloc_domain_release(BeamAllocDomain *domain,void *allocation)
{
    BeamBlock *block;
    if(!domain || !allocation) return BEAM_ALLOC_INVALID;
    for(block=domain->blocks;block;block=block->info.next)
        if((void *)(block+1)==allocation) return release_block(domain,block);
    return BEAM_ALLOC_INVALID;
}
BeamAllocStatus beam_alloc_domain_destroy(BeamAllocDomain *domain)
{
    BeamSystemAllocator system;
    if(!domain || !domain->system.allocate) return BEAM_ALLOC_INVALID;
    if(domain->blocks || domain->block_count || domain->children || domain->work || domain->failed_work) return BEAM_ALLOC_BUSY;
    if(domain->current) abort();
    if(domain->parent) {
        if(!domain->parent->children) abort();
        --domain->parent->children;
        memset(domain,0,sizeof(*domain)); return BEAM_ALLOC_OK;
    }
    system=domain->system; system.release(system.context,domain); return BEAM_ALLOC_OK;
}
BeamAllocUsage beam_alloc_domain_usage(const BeamAllocDomain *domain)
{ return (BeamAllocUsage){domain->current,domain->peak,domain->limit}; }
void beam_alloc_domain_begin_operation(BeamAllocDomain *domain) { assert(!domain->failed_work); domain->failure=BEAM_ALLOC_OK; }
BeamAllocStatus beam_alloc_domain_failure(const BeamAllocDomain *domain) { return domain->failure; }
/* Scalar credit checks live with the allocator primitive so raw allocator/image
 * tools do not acquire a dependency on the Engine/executor merely to stay unmetered. */
uint64_t beam_work_bulk_units(uint64_t quantity) { return quantity/16+(quantity%16!=0); }
int beam_work_budget_charge(BeamWorkBudget *budget,uint64_t units)
{
    if(!budget) return 1;
    if(budget->exhausted) return 0;
    if(units>budget->remaining) {
        budget->remaining=0; budget->denied_charge=units; budget->exhausted=1; return 0;
    }
    budget->remaining-=units; return 1;
}
void beam_work_domain_borrow(BeamAllocDomain *domain,BeamWorkBudget *budget)
{ assert(!budget || budget->domain==domain); domain->work=budget; }
BeamWorkBudget *beam_work_domain_owner(const BeamAllocDomain *domain) { return domain->work; }
int beam_work_domain_charge(BeamAllocDomain *domain,uint64_t units)
{
    if(domain->failure==BEAM_ALLOC_WORK_LIMIT) return 0;
    if(beam_work_budget_charge(domain->work,units)) return 1;
    if(domain->failure==BEAM_ALLOC_OK) {
        domain->failure=BEAM_ALLOC_WORK_LIMIT;
        assert(domain->work && domain->work->references<SIZE_MAX);
        ++domain->work->references; domain->failed_work=domain->work;
    }
    return 0;
}
