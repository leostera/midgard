/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "work_budget_internal.h"
#include "world_internal.h"
#include "process_internal.h"
static BeamWorkBudget *create(BeamWorld *world)
{
    void *memory;
    if(!world || world->phase>=BEAM_WORLD_STOPPING || !world->limits.invocation_work) return NULL;
    if(beam_alloc_domain_allocate(&world->domain,sizeof(BeamWorkBudget),&memory)!=BEAM_ALLOC_OK) return NULL;
    BeamWorkBudget *budget=memory; memset(budget,0,sizeof(*budget));
    budget->world=world; budget->domain=&world->domain; budget->references=1;
    budget->limit=budget->remaining=world->limits.invocation_work;
    budget->next=world->budgets;
    if(budget->next) budget->next->previous=budget;
    world->budgets=budget; return budget;
}
BeamWorkBudget *beam_work_budget_create(BeamWorld *world)
{
    assert(!world || beam_world_host_borrowed(world)); // Only an independently admitted host invocation creates credit.
    return create(world);
}
BeamWorkBudget *beam_work_budget_create_delivery(BeamWorld *world) { return create(world); }
BeamAllocStatus beam_work_budget_retain(BeamWorkBudget *budget)
{
    if(!budget) return BEAM_ALLOC_OK;
    if(!budget->references) abort();
    if(budget->references==SIZE_MAX) return BEAM_ALLOC_LIMIT;
    ++budget->references; return BEAM_ALLOC_OK;
}
void beam_work_budget_release(BeamWorkBudget *budget)
{
    if(!budget) return;
    if(!budget->references) abort();
    if(--budget->references) return;
    BeamWorld *world=budget->world;
    if(budget->call || world->domain.work==budget) abort();
    if(budget->previous) budget->previous->next=budget->next;
    else if(world->budgets==budget) world->budgets=budget->next;
    else abort();
    if(budget->next) budget->next->previous=budget->previous;
    beam_release(&world->domain,budget);
}
void beam_work_budget_escape(BeamWorkBudget *budget) { if(budget) budget->escaped=1; }
BeamWorkUsage beam_work_budget_usage(const BeamWorkBudget *budget)
{ return (BeamWorkUsage){budget->limit,budget->remaining,budget->denied_charge,budget->exhausted,budget->escaped}; }
BeamAllocStatus beam_work_process_prepare(BeamWorkBudget *budget,BeamWorkProcessLease *out)
{
    if(!out) return BEAM_ALLOC_INVALID;
    *out=(BeamWorkProcessLease){0};
    BeamAllocStatus status=beam_work_budget_retain(budget);
    if(status!=BEAM_ALLOC_OK) return status;
    status=beam_work_budget_retain(budget);
    if(status!=BEAM_ALLOC_OK) { beam_work_budget_release(budget); return status; }
    out->birth=out->active=budget; return BEAM_ALLOC_OK;
}
void beam_work_process_abort(BeamWorkProcessLease *lease)
{
    beam_work_budget_release(lease->birth); beam_work_budget_release(lease->active);
    *lease=(BeamWorkProcessLease){0};
}
void beam_work_process_publish(BeamProcess *process,BeamWorkProcessLease *lease)
{
    assert(!process->work_birth && !process->work_active && !process->work_previous && !process->work_candidate);
    assert(!lease->birth || process->entry_module->space==lease->birth->world->space);
    process->work_birth=lease->birth; process->work_active=lease->active;
    *lease=(BeamWorkProcessLease){0};
}
void beam_work_process_release(BeamProcess *process)
{
    beam_work_budget_release(process->work_birth); beam_work_budget_release(process->work_active);
    beam_work_budget_release(process->work_previous);
    process->work_birth=process->work_active=process->work_previous=NULL; process->work_candidate=NULL;
}
void beam_work_domain_clear_failure(BeamAllocDomain *domain)
{
    assert(!domain->work);
    BeamWorkBudget *failed=domain->failed_work; domain->failed_work=NULL;
    beam_work_budget_release(failed);
}
void beam_work_cross_effect(BeamWorkBudget *source,BeamWorkBudget *target)
{
    if(source!=target) { beam_work_budget_escape(source); beam_work_budget_escape(target); }
}
int beam_work_receive_begin(BeamProcess *process,BeamMessage *candidate)
{
    if(!candidate || process->work_candidate==candidate) return 1;
    if(process->work_candidate) abort();
    if(beam_work_budget_retain(candidate->budget)!=BEAM_ALLOC_OK) {
        process->status=BEAM_PROCESS_LIMIT; return 0;
    }
    process->work_previous=process->work_active; // Transfer, not an additional lease.
    process->work_active=candidate->budget; process->work_candidate=candidate;
    beam_work_domain_borrow(process->entry_module->space->domain,process->work_active);
    return 1;
}
void beam_work_receive_end(BeamProcess *process,int consumed)
{
    if(!process->work_candidate) return; // Explicit unmetered raw component cursor.
    BeamWorkBudget *released=consumed?process->work_previous:process->work_active;
    if(!consumed) process->work_active=process->work_previous;
    process->work_previous=NULL; process->work_candidate=NULL;
    beam_work_domain_borrow(process->entry_module->space->domain,process->work_active);
    beam_work_budget_release(released);
}
