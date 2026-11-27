/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Ledger/lease tests only; production instruction/helper wiring is separate.
 */
#include "world_internal.h"
#include "work_budget_internal.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"CHECK %d: %s\n",__LINE__,#c); abort(); } } while(0)
typedef struct { int fail_next; } FailingAllocator;
static void *allocate_once_failure(void *context,size_t bytes)
{
    FailingAllocator *allocator=context;
    if(allocator->fail_next) { allocator->fail_next=0; return NULL; }
    return malloc(bytes);
}
static void retire(BeamWorld *world)
{
    BeamReclamation *reclamation;
    CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK && beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK);
    beam_reclamation_release(reclamation); beam_world_release(world);
}
int main(void)
{
    BeamEngine *engine; BeamWorld *world,*maximum;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    BeamResourceOverrides limits={.has_work=1,.invocation_work=5};
    CHECK(beam_world_create_with_overrides(engine,&limits,&world)==BEAM_WORLD_OK);
    limits.invocation_work=UINT64_MAX;
    CHECK(beam_world_create_with_overrides(engine,&limits,&maximum)==BEAM_WORLD_OK);
    beam_engine_enter(engine);
    size_t before=beam_alloc_domain_usage(&world->domain).current;
    BeamWorkBudget *a=beam_work_budget_create(world),*b=beam_work_budget_create(world);
    CHECK(a && b && a!=b && beam_work_budget_usage(a).remaining==5);
    BeamWorkProcessLease prepared;
    CHECK(beam_work_process_prepare(a,&prepared)==BEAM_ALLOC_OK && a->references==3);
    beam_work_process_abort(&prepared);
    CHECK(a->references==1 && !prepared.birth && !prepared.active);
    size_t owned=beam_alloc_domain_usage(&world->domain).current; CHECK(owned>before);
    CHECK(beam_work_budget_retain(a)==BEAM_ALLOC_OK); // A child/message lease, not a renewed allowance.
    a->references=SIZE_MAX;
    CHECK(beam_work_budget_retain(a)==BEAM_ALLOC_LIMIT && a->references==SIZE_MAX);
    a->references=2;
    CHECK(beam_work_budget_charge(a,2) && beam_work_budget_charge(a,0));
    CHECK(beam_work_budget_usage(a).remaining==3 && beam_work_budget_usage(b).remaining==5);
    CHECK(beam_work_budget_charge(a,3) && !beam_work_budget_usage(a).exhausted);
    CHECK(!beam_work_budget_charge(a,1) && beam_work_budget_usage(a).exhausted);
    CHECK(!beam_work_budget_charge(a,0) && beam_work_budget_usage(a).denied_charge==1);
    CHECK(beam_work_budget_charge(b,2) && beam_work_budget_usage(b).remaining==3);
    beam_work_budget_escape(a); CHECK(beam_work_budget_usage(a).escaped);
    beam_work_domain_borrow(&world->domain,a); CHECK(!beam_work_domain_charge(&world->domain,1));
    CHECK(world->domain.failed_work==a && a->references==3);
    beam_work_domain_borrow(&world->domain,b); CHECK(!beam_work_domain_charge(&world->domain,0));
    CHECK(b->remaining==3 && world->domain.failed_work==a);
    beam_work_domain_borrow(&world->domain,NULL);
    void *denied=NULL;
    CHECK(beam_alloc_domain_allocate(&world->domain,SIZE_MAX,&denied)==BEAM_ALLOC_WORK_LIMIT && !denied);
    CHECK(beam_alloc_domain_failure(&world->domain)==BEAM_ALLOC_WORK_LIMIT); // Later memory denial cannot erase the first owner.
    beam_work_budget_release(a); beam_work_budget_release(a);
    CHECK(a->references==1 && beam_alloc_domain_usage(&world->domain).current==owned);
    beam_work_domain_clear_failure(&world->domain); beam_alloc_domain_begin_operation(&world->domain);
    beam_work_budget_release(b);
    CHECK(!world->budgets && beam_alloc_domain_usage(&world->domain).current==before);
    // A pre-existing memory denial likewise remains the operation's primary
    // terminal cause if a later helper tries and fails to charge work.
    beam_alloc_domain_begin_operation(&world->domain);
    BeamWorkBudget *first=beam_work_budget_create(world); CHECK(first);
    size_t old_limit=world->domain.limit; world->domain.limit=world->domain.current;
    void *denied_memory=NULL;
    CHECK(beam_alloc_domain_allocate(&world->domain,1,&denied_memory)==BEAM_ALLOC_LIMIT);
    beam_work_domain_borrow(&world->domain,first);
    CHECK(!beam_work_domain_charge(&world->domain,UINT64_MAX));
    CHECK(beam_alloc_domain_failure(&world->domain)==BEAM_ALLOC_LIMIT && !world->domain.failed_work);
    beam_work_domain_borrow(&world->domain,NULL); beam_work_budget_release(first);
    world->domain.limit=old_limit; beam_alloc_domain_begin_operation(&world->domain);
    BeamWorkBudget *oom_first=beam_work_budget_create(world); CHECK(oom_first);
    BeamSystemAllocator original=world->domain.system; FailingAllocator failing={1};
    world->domain.system=(BeamSystemAllocator){&failing,allocate_once_failure,original.release};
    beam_work_domain_borrow(&world->domain,oom_first); void *oom=NULL;
    CHECK(beam_alloc_domain_allocate(&world->domain,1,&oom)==BEAM_ALLOC_NO_MEMORY && !oom);
    CHECK(!beam_work_domain_charge(&world->domain,UINT64_MAX));
    CHECK(beam_alloc_domain_failure(&world->domain)==BEAM_ALLOC_NO_MEMORY && !world->domain.failed_work);
    beam_work_domain_borrow(&world->domain,NULL); world->domain.system=original;
    beam_work_budget_release(oom_first); beam_alloc_domain_begin_operation(&world->domain);
    BeamWorkBudget *full=beam_work_budget_create(maximum); CHECK(full);
    CHECK(beam_work_budget_charge(full,UINT64_MAX) && beam_work_budget_usage(full).remaining==0);
    CHECK(!beam_work_budget_charge(full,1)); beam_work_budget_release(full);
    CHECK(beam_work_bulk_units(0)==0 && beam_work_bulk_units(1)==1 && beam_work_bulk_units(16)==1);
    CHECK(beam_work_bulk_units(17)==2 && beam_work_bulk_units(UINT64_MAX)==UINT64_MAX/16+1);
    CHECK(beam_work_budget_charge(NULL,UINT64_MAX)); // Explicit management/component sentinel only.
    beam_engine_leave(engine);
    retire(world); retire(maximum); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_WORK_LEDGER_OK fresh_owners=true inherited_credit=true no_retry_reset=true checked_threshold=true leases_accounted=true failing_owner_retained=true first_failure_preserved=true physical_release=true runtime_enforcement=false");
}
