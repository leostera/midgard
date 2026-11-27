/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Collector preparation tests, not BEAM interpretation on the host thread.
 */
#include "world_internal.h"
#include "process_internal.h"
#include "binary.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"CHECK %d: %s\n",__LINE__,#c); abort(); } } while(0)
typedef struct { size_t allocations,live,calls,fail,watched_frees; void *watched; } Host;
typedef union { max_align_t alignment; size_t bytes; } Header;
static void *allocate(void *context,size_t bytes)
{
    Host *host=context; if(++host->calls==host->fail) return NULL;
    Header *header=malloc(sizeof(*header)+bytes); if(!header) return NULL;
    header->bytes=bytes; ++host->allocations; ++host->live; return header+1;
}
static void release(void *context,void *p)
{
    Host *host=context; Header *header=(Header *)p-1; CHECK(host->live); --host->live;
    /* The domain prepends its own allocation header; watch the containing
     * physical allocation rather than assuming its payload is the callback. */
    if(host->watched && (uintptr_t)host->watched>=(uintptr_t)p &&
       (uintptr_t)host->watched-(uintptr_t)p<header->bytes) {
        memset(p,0xa5,header->bytes); ++host->watched_frees;
    }
    free(header);
}
static BeamBytesView text(const char *value) { return (BeamBytesView){(const unsigned char *)value,strlen(value)}; }
static BeamWorldResourceUsage usage(BeamWorld *world)
{ BeamWorldResourceUsage result; CHECK(beam_world_resource_usage(world,&result)==BEAM_WORLD_OK); return result; }
static void stop(BeamWorld *world)
{
    BeamReclamation *reclamation;
    CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_poll(reclamation)==BEAM_WORLD_OK && beam_reclamation_consume(reclamation)==BEAM_WORLD_OK);
    CHECK(usage(world).current==0); beam_reclamation_release(reclamation); beam_world_release(world);
}
static void load(BeamWorld *world,const void *bytes,size_t size)
{ CHECK(beam_world_load(world,(BeamBytesView){bytes,size})==BEAM_WORLD_OK); }
static BeamProcess *prepared(BeamWorld *world)
{
    BeamProcess *process; BeamCodeEntry *entry; Eterm module,function;
    BeamBytesView m=text("memory_slice"),f=text("identity");
    const unsigned char input[4]={1,2,3,4};
    beam_engine_enter(world->engine);
    CHECK(beam_atoms_find(world->space->atoms,m.data,m.size,&module)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(world->space->atoms,f.data,f.size,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module,function,1,&entry)==BEAM_CODE_OK);
    BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
    BeamWorkProcessLease lease; CHECK(beam_work_process_prepare(budget,&lease)==BEAM_ALLOC_OK);
    CHECK(beam_process_create_binary(entry,input,sizeof(input),1024*1024,&process)==BEAM_PROCESS_READY);
    beam_work_process_publish(process,&lease); beam_work_budget_release(budget);
    CHECK(!lease.birth && !lease.active && process->work_birth==process->work_active);
    beam_code_entry_release(entry); beam_engine_leave(world->engine); return process;
}
static void destroy(BeamWorld *world,BeamProcess *process)
{ beam_engine_enter(world->engine); beam_process_destroy(process); beam_engine_leave(world->engine); }
static void check_input(BeamProcess *process)
{
    BeamBitstringView view;
    CHECK(beam_bitstring_view(process->reg[0],&view) && view.bit_size==32 && view.bit_offset==0);
    CHECK(view.data[0]==1 && view.data[3]==4);
}
static void target_gc(BeamEngine *engine,Host *host,const void *bytes,size_t size)
{
    for(unsigned exhausted=0;exhausted<2;++exhausted) {
        BeamWorld *world; BeamResourceOverrides limits={.has_work=1,.invocation_work=exhausted?1:10000000};
        CHECK(beam_world_create_with_overrides(engine,&limits,&world)==BEAM_WORLD_OK);
        load(world,bytes,size); BeamProcess *caller=prepared(world),*target=prepared(world);
        beam_engine_enter(engine);
        Eterm pid; CHECK(beam_process_identity(target,&pid)==BEAM_PROCESS_READY);
        Eterm root=target->reg[0]; target->reg[MAX_REG-1]=root;
        Eterm *old=target->heap,*caller_heap=caller->heap; caller->reg[0]=pid;
        uint64_t target_credit=beam_work_budget_usage(target->work_active).remaining;
        host->watched=old; host->watched_frees=0;
        size_t allocations=host->allocations;
        beam_work_domain_borrow(&world->domain,caller->work_active);
        if(!exhausted) host->fail=host->calls+1;
        CHECK(is_non_value(beam_bif_garbage_collect_1(caller,caller->reg,NULL)));
        CHECK(caller->status==(exhausted?BEAM_PROCESS_WORK_LIMIT:BEAM_PROCESS_NO_MEMORY));
        CHECK(target->heap==old && target->reg[0]==root && target->reg[MAX_REG-1]==root && !target->collections);
        CHECK(target->status==BEAM_PROCESS_READY && !host->watched_frees && host->allocations==allocations);
        CHECK(!beam_work_budget_usage(caller->work_active).escaped && !beam_work_budget_usage(target->work_active).escaped);
        host->fail=0; beam_work_domain_borrow(&world->domain,NULL);
        beam_work_domain_clear_failure(&world->domain); beam_alloc_domain_begin_operation(&world->domain);
        if(!exhausted) {
            beam_work_domain_borrow(&world->domain,caller->work_active); caller->status=BEAM_PROCESS_READY;
            CHECK(beam_bif_garbage_collect_1(caller,caller->reg,NULL)==am_true);
            CHECK(target->heap!=old && host->watched_frees==1 && target->collections==1);
            CHECK(target->reg[0]!=root && target->reg[MAX_REG-1]==target->reg[0]); check_input(target);
            CHECK(caller->heap==caller_heap && !caller->collections && caller->reg[0]==pid);
            CHECK(beam_work_budget_usage(caller->work_active).escaped && beam_work_budget_usage(target->work_active).escaped);
        }
        CHECK(beam_work_budget_usage(target->work_active).remaining==target_credit);
        host->watched=NULL; beam_work_domain_borrow(&world->domain,NULL);
        beam_process_destroy(target);
        if(!exhausted) {
            beam_work_domain_borrow(&world->domain,caller->work_active);
            CHECK(beam_bif_garbage_collect_1(caller,caller->reg,NULL)==am_false);
            caller->reg[0]=make_small(1);
            CHECK(is_non_value(beam_bif_garbage_collect_1(caller,caller->reg,NULL)) && caller->freason==BEAM_EXC_BADARG);
            beam_work_domain_borrow(&world->domain,NULL);
        }
        beam_process_destroy(caller); beam_engine_leave(engine); stop(world);
    }
    puts("CORE_TARGET_GC_OK full_x_bank=true target_moves=true caller_does_not_move=true caller_charged=true target_credit_unchanged=true failed_collection_private=true successful_cross_effect=true allocation_retry=true dead_false=true invalid_badarg=true");
}
static void explicit_gc(BeamEngine *engine,Host *host,const void *bytes,size_t size)
{
    for(unsigned exhausted=0;exhausted<2;++exhausted) {
        BeamWorld *world; BeamResourceOverrides limits={.has_work=1,.invocation_work=exhausted?1:10000000};
        CHECK(beam_world_create_with_overrides(engine,&limits,&world)==BEAM_WORLD_OK);
        load(world,bytes,size); BeamProcess *p=prepared(world);
        beam_engine_enter(engine);
        Eterm *old=p->heap; Eterm root=p->reg[0]; p->construction_root=root; p->heap_reserved=7;
        host->watched=old; host->watched_frees=0;
        size_t allocations=host->allocations;
        beam_work_domain_borrow(&world->domain,p->work_active);
        if(!exhausted) host->fail=host->calls+1;
        CHECK(is_non_value(beam_bif_garbage_collect_0(p,p->reg,NULL)));
        CHECK(p->status==(exhausted?BEAM_PROCESS_WORK_LIMIT:BEAM_PROCESS_NO_MEMORY));
        CHECK(p->heap==old && p->reg[0]==root && p->construction_root==root && !p->collections);
        CHECK(!host->watched_frees && host->allocations==allocations && p->heap_reserved==7); check_input(p);
        host->fail=0; beam_work_domain_borrow(&world->domain,NULL);
        beam_work_domain_clear_failure(&world->domain); beam_alloc_domain_begin_operation(&world->domain);
        if(!exhausted) {
            beam_work_domain_borrow(&world->domain,p->work_active); p->status=BEAM_PROCESS_READY;
            CHECK(beam_bif_garbage_collect_0(p,p->reg,NULL)==am_true);
            CHECK(p->heap!=old && host->watched_frees==1 && p->collections==1 && p->reg[0]==NIL);
            CHECK(p->construction_root!=root && p->heap_reserved==7);
            CHECK((size_t)(p->stop-p->htop)>=7+S_RESERVED);
            p->reg[0]=p->construction_root; check_input(p);
        }
        host->watched=NULL;
        beam_work_domain_borrow(&world->domain,NULL); beam_engine_leave(engine);
        destroy(world,p); stop(world);
    }
    puts("CORE_EXPLICIT_GC_OK moving_side_root=true dead_x_cleared=true physical_release_poisoned=true allocation_retry=true work_before_forwarding=true reservation_preserved=true");
}
int main(int argc,char **argv)
{
    CHECK(argc==1 || argc==2);
    Host host={0}; BeamSystemAllocator allocator={&host,allocate,release}; BeamEngine *engine; BeamWorld *probe;
    CHECK(beam_engine_create(&allocator,&engine)==BEAM_ENGINE_OK);
    CHECK(beam_world_create(engine,&probe)==BEAM_WORLD_OK);
    if(argc==1) {
        stop(probe); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
        CHECK(!host.live); puts("CORE_MEMORY_GATE_OK scope_balance=true execution=false"); return 0;
    }
    FILE *file=fopen(argv[1],"rb"); CHECK(file && !fseek(file,0,SEEK_END)); long length=ftell(file);
    CHECK(length>0 && !fseek(file,0,SEEK_SET)); void *bytes=malloc((size_t)length);
    CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    load(probe,bytes,(size_t)length); BeamProcess *p=prepared(probe); Eterm *old=p->heap;
    beam_engine_enter(engine);
    CHECK(beam_process_collect_live(p,0,1) && p->heap!=old && p->collections==1); check_input(p);
    beam_engine_leave(engine);
    size_t peak=usage(probe).peak; destroy(probe,p); stop(probe);
    BeamResourceOverrides limits={.has_memory=1,.memory_bytes=peak}; BeamWorld *exact,*lower;
    CHECK(beam_world_create_with_overrides(engine,&limits,&exact)==BEAM_WORLD_OK);
    --limits.memory_bytes;
    CHECK(beam_world_create_with_overrides(engine,&limits,&lower)==BEAM_WORLD_OK);
    load(exact,bytes,(size_t)length); load(lower,bytes,(size_t)length);
    BeamProcess *a=prepared(exact),*b=prepared(lower); old=b->heap; Eterm root=b->reg[0];
    size_t before=usage(lower).current,callbacks=host.allocations;
    beam_engine_enter(engine); beam_alloc_domain_begin_operation(&lower->domain);
    CHECK(!beam_process_collect_live(b,0,1));
    CHECK(beam_alloc_domain_failure(&lower->domain)==BEAM_ALLOC_LIMIT && host.allocations==callbacks);
    CHECK(b->heap==old && b->reg[0]==root && !b->collections); check_input(b);
    beam_engine_leave(engine); CHECK(usage(lower).current==before);
    beam_engine_enter(engine); CHECK(beam_process_collect_live(a,0,1)); check_input(a); beam_engine_leave(engine);
    CHECK(usage(exact).peak==peak); // Simultaneously retained old/new heaps, not logical live terms.
    destroy(lower,b); destroy(exact,a); stop(lower); stop(exact);
    // Exercise real collector credit before forwarding, independently of memory
    // admission. This is native collector testing, never host BEAM execution.
    BeamWorld *work_probe; CHECK(beam_world_create(engine,&work_probe)==BEAM_WORLD_OK);
    load(work_probe,bytes,(size_t)length); p=prepared(work_probe);
    beam_engine_enter(engine); beam_alloc_domain_begin_operation(&work_probe->domain);
    uint64_t credit=beam_work_budget_usage(p->work_active).remaining;
    beam_work_domain_borrow(&work_probe->domain,p->work_active);
    CHECK(beam_process_collect_live(p,0,1)); check_input(p);
    uint64_t gc_work=credit-beam_work_budget_usage(p->work_active).remaining; CHECK(gc_work>MAX_REG);
    beam_work_domain_borrow(&work_probe->domain,NULL); beam_engine_leave(engine);
    destroy(work_probe,p); stop(work_probe);
    limits=(BeamResourceOverrides){.has_work=1,.invocation_work=gc_work};
    CHECK(beam_world_create_with_overrides(engine,&limits,&exact)==BEAM_WORLD_OK);
    --limits.invocation_work; CHECK(beam_world_create_with_overrides(engine,&limits,&lower)==BEAM_WORLD_OK);
    load(exact,bytes,(size_t)length); load(lower,bytes,(size_t)length);
    a=prepared(exact); b=prepared(lower); old=b->heap; root=b->reg[0]; callbacks=host.allocations;
    beam_engine_enter(engine); beam_alloc_domain_begin_operation(&lower->domain);
    beam_work_domain_borrow(&lower->domain,b->work_active);
    CHECK(!beam_process_collect_live(b,0,1));
    CHECK(beam_alloc_domain_failure(&lower->domain)==BEAM_ALLOC_WORK_LIMIT && b->heap==old && b->reg[0]==root && !b->collections);
    check_input(b);
    // A denial at allocation preparation can allocate no block; any prefix
    // before that point is still physically released without forwarding roots.
    CHECK(host.allocations==callbacks);
    beam_work_domain_borrow(&lower->domain,NULL); beam_work_domain_clear_failure(&lower->domain);
    beam_work_domain_borrow(&exact->domain,a->work_active);
    CHECK(beam_process_collect_live(a,0,1) && !beam_work_budget_usage(a->work_active).remaining); check_input(a);
    beam_work_domain_borrow(&exact->domain,NULL); beam_engine_leave(engine);
    destroy(lower,b); destroy(exact,a); stop(lower); stop(exact);
    printf("CORE_WORK_GC_OK exact_units=%llu threshold=true before_forwarding=true roots_preserved=true peer_collects=true physical_release=true execution=false\n",(unsigned long long)gc_work);
    explicit_gc(engine,&host,bytes,(size_t)length);
    target_gc(engine,&host,bytes,(size_t)length); free(bytes);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!host.live);
    printf("CORE_MEMORY_GC_OK exact_peak=%zu old_plus_new=true denial_before_forwarding=true roots_preserved=true peer_collects=true final_balance=true execution=false\n",peak);
}
