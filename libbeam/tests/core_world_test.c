/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#define _POSIX_C_SOURCE 200809L
#include "world_internal.h"
#include "pid_table.h"
#include "process_internal.h"
#include "work_budget_internal.h"
#include "exit_signal.h"
#include <stdio.h>
#include <stdatomic.h>
#include <time.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct {
    size_t live,bytes,host_calls,fail_host,capture_size;
    int capture_next;
    size_t worker_calls,fail_worker;
    pthread_t host;
} Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t size)
{
    Memory *m=context; Header *h;
    if(pthread_equal(pthread_self(),m->host)) {
        if(m->capture_next) { m->capture_size=size; m->capture_next=0; }
        if(++m->host_calls==m->fail_host) return NULL;
    } else if(++m->worker_calls==m->fail_worker) return NULL;
    h=malloc(sizeof(*h)+size); if(!h) return NULL;
    h->size=size; ++m->live; m->bytes+=size; return h+1;
}
static void release(void *context,void *pointer)
{
    Memory *m=context; Header *h=(Header *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size;
    memset(pointer,0xa5,h->size); free(h);
}
static BeamBytesView text(const char *s) { return (BeamBytesView){(const unsigned char *)s,strlen(s)}; }
static const BeamBytesView empty={NULL,0};
static BeamEngine *create(Memory *m)
{
    BeamSystemAllocator cb={m,allocate,release}; BeamEngine *engine;
    m->host=pthread_self(); CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK); return engine;
}
static BeamWorldStatus await_call(BeamCall *call,BeamBytesView *view)
{
    BeamWorldStatus status; size_t i; const struct timespec delay={0,1000000};
    for(i=0;i<5000;++i) {
        status=beam_call_poll(call,view); if(status!=BEAM_WORLD_PENDING) return status;
        nanosleep(&delay,NULL);
    }
    CHECK(0); return BEAM_WORLD_PENDING;
}
static void reclaimed(BeamReclamation *r)
{
    size_t i; const struct timespec delay={0,1000000};
    for(i=0;i<5000 && beam_reclamation_poll(r)==BEAM_WORLD_PENDING;++i) nanosleep(&delay,NULL);
    CHECK(beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_poll(r)==BEAM_WORLD_CLOSED && beam_reclamation_consume(r)==BEAM_WORLD_CLOSED);
}
static void expect(BeamCall *call,BeamWorldStatus status)
{
    BeamBytesView view; CHECK(await_call(call,&view)==status);
    CHECK(beam_call_consume(call)==BEAM_WORLD_OK && beam_call_consume(call)==BEAM_WORLD_CLOSED);
    CHECK(beam_call_cancel(call)==BEAM_WORLD_CLOSED);
    CHECK(beam_call_poll(call,&view)==BEAM_WORLD_CLOSED && !view.data && !view.size); beam_call_release(call);
}
static void balanced(BeamEngine *e,Memory *m,size_t live,size_t bytes)
{
    beam_engine_enter(e); CHECK(m->live==live && m->bytes==bytes); beam_engine_leave(e);
}
static void construction(void)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world;
    size_t live=m.live,bytes=m.bytes,calls=m.host_calls,i;
    CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK); calls=m.host_calls-calls;
    CHECK(engine->worlds==world && world->space && !engine->worker_started);
    beam_world_release(world); balanced(engine,&m,live,bytes);
    for(i=1;i<=calls;++i) {
        m.fail_host=m.host_calls+i;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_NO_MEMORY && !world);
        CHECK(!engine->worlds && !engine->spaces); balanced(engine,&m,live,bytes); m.fail_host=0;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK); beam_world_release(world);
        balanced(engine,&m,live,bytes);
    }
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    CHECK(!m.live && !m.bytes);
    printf("CORE_WORLD_COMPONENT_OK construction_prefixes=%zu retry=true physical_release=true execution=false\n",calls);
}
static BeamBytesView image(const char *path)
{
    FILE *f=fopen(path,"rb"); long length; unsigned char *data;
    CHECK(f && !fseek(f,0,SEEK_END)); length=ftell(f);
    CHECK(length>0 && length<8*1024*1024 && !fseek(f,0,SEEK_SET));
    data=malloc((size_t)length); CHECK(data && fread(data,1,(size_t)length,f)==(size_t)length && !fclose(f));
    return (BeamBytesView){data,(size_t)length};
}
static void admission_failures(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world; BeamCall *call;
    size_t live,bytes,calls,i; unsigned char input[65]={0}; BeamBytesView view={input,sizeof(input)};
    CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
    calls=m.host_calls;
    CHECK(beam_world_start(world,text("async_slice"),text("identity"),view,&call)==BEAM_WORLD_OK);
    calls=m.host_calls-calls; expect(call,BEAM_WORLD_OK); beam_world_release(world);
    for(i=1;i<=calls;++i) {
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
        beam_engine_enter(engine); live=m.live; bytes=m.bytes; beam_engine_leave(engine);
        m.fail_host=m.host_calls+i;
        CHECK(beam_world_start(world,text("async_slice"),text("identity"),view,&call)==BEAM_WORLD_NO_MEMORY && !call);
        beam_engine_enter(engine);
        CHECK(world->phase==BEAM_WORLD_LOADING && !world->calls && !world->outstanding && !world->queued_bytes);
        beam_engine_leave(engine); balanced(engine,&m,live,bytes); m.fail_host=0;
        CHECK(beam_world_start(world,text("async_slice"),text("identity"),view,&call)==BEAM_WORLD_OK);
        expect(call,BEAM_WORLD_OK); beam_world_release(world);
    }
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    printf("CORE_WORLD_ADMISSION_OK failure_prefixes=%zu start_rollback=true retry=true\n",calls);
}
static void execution(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *a,*b,*replacement;
    BeamCall *call,*loops[16],*retained,*peer; BeamReclamation *stopped; BeamBytesView view;
    unsigned char input[65],host_reply[65]; size_t i; memset(input,0x6b,sizeof(input));
    CHECK(beam_world_create(engine,&a)==BEAM_WORLD_OK && beam_world_create(engine,&b)==BEAM_WORLD_OK);
    CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_INVALID_STATE && !call);
    CHECK(beam_world_load(a,text("not BEAM"))==BEAM_WORLD_BAD_BEAM);
    CHECK(beam_world_load(a,code)==BEAM_WORLD_OK && beam_world_load(b,code)==BEAM_WORLD_OK);
    CHECK(beam_world_start(a,text("absent"),text("identity"),empty,&call)==BEAM_WORLD_NOT_FOUND && !call);
    CHECK(beam_world_start(a,text("async_slice"),text("identity"),(BeamBytesView){input,sizeof(input)},&call)==BEAM_WORLD_OK);
    CHECK(beam_world_start(b,text("async_slice"),text("identity"),empty,&peer)==BEAM_WORLD_OK);
    memset(input,0,sizeof(input)); CHECK(await_call(call,&view)==BEAM_WORLD_OK && view.size==sizeof(input));
    CHECK(view.data[0]==0x6b); memcpy(host_reply,view.data,sizeof(host_reply));
    expect(call,BEAM_WORLD_OK); expect(peer,BEAM_WORLD_OK);
    CHECK(beam_world_load(a,code)==BEAM_WORLD_INVALID_STATE);
    CHECK(beam_world_start(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_INVALID_STATE);
    CHECK(beam_world_call(a,text("async_slice"),text("crash"),empty,&call)==BEAM_WORLD_OK); expect(call,BEAM_WORLD_EXCEPTION);
    CHECK(beam_world_call(a,text("async_slice"),text("info"),empty,&call)==BEAM_WORLD_OK); expect(call,BEAM_WORLD_BAD_RESULT);
    /* Fail the real worker's host-output copy, not admission or guest execution. */
    beam_engine_enter(engine); m.fail_worker=m.worker_calls+1; beam_engine_leave(engine);
    CHECK(beam_world_call(a,text("async_slice"),text("identity"),(BeamBytesView){input,sizeof(input)},&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_NO_MEMORY);
    beam_engine_enter(engine); m.fail_worker=0; beam_engine_leave(engine);
    CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_OK); expect(call,BEAM_WORLD_OK);
    {
        BeamCall *completed[64];
        for(i=0;i<64;++i) {
            CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&completed[i])==BEAM_WORLD_OK);
            CHECK(await_call(completed[i],&view)==BEAM_WORLD_OK && !view.size);
        }
        CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_FULL && !call);
        for(i=0;i<64;++i) expect(completed[i],BEAM_WORLD_OK);
    }
    for(i=0;i<16;++i) CHECK(beam_world_call(a,text("async_slice"),text("loop"),empty,&loops[i])==BEAM_WORLD_OK);
    CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_FULL && !call);
    beam_call_release(loops[0]); loops[0]=NULL; /* pending orphan keeps its reservation until completion/stop */
    CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_FULL);
    CHECK(beam_world_call(b,text("async_slice"),text("identity"),(BeamBytesView){input,sizeof(input)},&retained)==BEAM_WORLD_OK);
    CHECK(await_call(retained,&view)==BEAM_WORLD_OK && view.size==sizeof(input));
    m.fail_host=m.host_calls+1;
    CHECK(beam_world_stop(a,&stopped)==BEAM_WORLD_NO_MEMORY && !stopped); m.fail_host=0;
    CHECK(beam_world_call(b,text("async_slice"),text("identity"),empty,&peer)==BEAM_WORLD_OK);
    CHECK(beam_world_stop(a,&stopped)==BEAM_WORLD_OK);
    CHECK(beam_world_call(a,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_CLOSED);
    expect(peer,BEAM_WORLD_OK); reclaimed(stopped);
    beam_engine_enter(engine); CHECK(a->phase==BEAM_WORLD_RECLAIMED && !a->space); beam_engine_leave(engine);
    for(i=1;i<16;++i) expect(loops[i],BEAM_WORLD_CANCELLED);
    beam_reclamation_release(stopped);
    CHECK(beam_world_create(engine,&replacement)==BEAM_WORLD_OK && beam_world_load(replacement,code)==BEAM_WORLD_OK);
    CHECK(beam_world_start(replacement,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_OK); expect(call,BEAM_WORLD_OK);
    beam_world_release(replacement); beam_world_release(a);
    CHECK(beam_world_stop(b,&stopped)==BEAM_WORLD_OK); reclaimed(stopped);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_BUSY);
    beam_engine_release(engine); /* surviving closed controls retain only the required parent */
    beam_world_release(b); beam_reclamation_release(stopped);
    CHECK(beam_call_poll(retained,&view)==BEAM_WORLD_OK && view.size==sizeof(input) && view.data[0]==0);
    expect(retained,BEAM_WORLD_OK); CHECK(!m.live && !m.bytes);
    for(i=0;i<sizeof(host_reply);++i) CHECK(host_reply[i]==0x6b);
    puts("CORE_WORLD_EXECUTION_OK worker=true copied_results=true peer_progress=true capacity=true stopped_reclaimed=true replacement=true owner_drop=true public_api=false");
}
static void three_registered_names(Eterm names)
{
    unsigned seen=0;
    while(is_list(names)) {
        Eterm name=CAR(list_val(names)); unsigned bit=name==am_true?1:name==am_false?2:name==am_ok?4:0;
        CHECK(bit && !(seen&bit)); seen|=bit; names=CDR(list_val(names));
    }
    CHECK(names==NIL && seen==7);
}
static void registry_queries(BeamBytesView code)
{
    Memory memory={0}; BeamEngine *engine=create(&memory);
    BeamWorld *world[2]; BeamProcess *processes[2]; Eterm pids[2];
    for(unsigned i=0;i<2;++i) {
        CHECK(beam_world_create(engine,&world[i])==BEAM_WORLD_OK && beam_world_load(world[i],code)==BEAM_WORLD_OK);
        beam_engine_enter(engine);
        Eterm module,function,input=NIL; BeamCodeEntry *entry;
        CHECK(beam_atoms_find(world[i]->space->atoms,"async_slice",11,&module)==BEAM_ATOM_OK);
        CHECK(beam_atoms_find(world[i]->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
        CHECK(beam_code_entry_acquire(world[i]->space,module,function,1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&input,1,64,&processes[i])==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        CHECK(beam_process_identity(processes[i],&pids[i])==BEAM_PROCESS_READY);
        CHECK(beam_registry_register(processes[i],am_true,pids[i])==BEAM_PROCESS_READY);
        beam_engine_leave(engine);
    }
    beam_engine_enter(engine);
    BeamProcess *p=processes[0]; BeamAllocDomain *domain=&world[0]->domain;
    {
        /* Bare PTAB component: a failed prefix must leave the first identity
         * available; a free first slot costs one visit, not full capacity. */
        BeamPidTable *table; BeamProcess *candidate; BeamCodeEntry *entry; Eterm function,input=NIL;
        CHECK(beam_pid_table_create(world[0]->space,8,&table)==BEAM_PID_OK);
        CHECK(beam_atoms_find(world[0]->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
        CHECK(beam_code_entry_acquire(world[0]->space,p->entry_module->name,function,1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&input,1,64,&candidate)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
        for(unsigned credit=0;credit<=1;++credit) {
            BeamWorkBudget *budget=beam_work_budget_create(world[0]); CHECK(budget);
            budget->limit=budget->remaining=credit; size_t calls=memory.host_calls;
            beam_work_domain_borrow(domain,budget);
            BeamPidStatus status=beam_pid_insert(table,&candidate->identity,candidate);
            if(!credit) CHECK(status==BEAM_PID_NO_MEMORY && !candidate->identity.owner && !beam_pid_count(table) && beam_alloc_domain_failure(domain)==BEAM_ALLOC_WORK_LIMIT);
            else CHECK(status==BEAM_PID_OK && candidate->identity.id==_TAG_IMMED1_PID && !budget->remaining && beam_pid_count(table)==1);
            CHECK(memory.host_calls==calls);
            beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
            beam_work_budget_release(budget);
        }
        beam_process_destroy(candidate); CHECK(beam_pid_table_destroy(table)==BEAM_PID_OK);
    }
    {
        BeamProcess *temporary; BeamCodeEntry *entry; Eterm function,input=NIL,dead;
        CHECK(beam_atoms_find(world[0]->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
        CHECK(beam_code_entry_acquire(world[0]->space,p->entry_module->name,function,1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&input,1,64,&temporary)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
        CHECK(beam_process_identity(temporary,&dead)==BEAM_PROCESS_READY); beam_process_destroy(temporary);
        CHECK(dead!=pids[0] && beam_bif_group_leader_0(p,p->reg,NULL)==pids[0]);
        CHECK(beam_bif_group_leader_0(processes[1],processes[1]->reg,NULL)==pids[1]);
        for(unsigned credit=0;credit<=2;++credit) {
            BeamWorkBudget *budget=beam_work_budget_create(world[0]); CHECK(budget);
            budget->limit=budget->remaining=credit;
            p->reg[0]=dead; p->reg[1]=pids[0]; p->status=BEAM_PROCESS_READY; p->freason=BEAM_EXC_NULL;
            size_t calls=memory.host_calls; beam_work_domain_borrow(domain,budget);
            Eterm result=beam_bif_group_leader_2(p,p->reg,NULL);
            if(credit<2) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && p->group_leader==pids[0]);
            else CHECK(result==am_true && p->group_leader==dead && !budget->remaining);
            CHECK(memory.host_calls==calls && processes[1]->group_leader==pids[1]);
            beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
            beam_work_budget_release(budget);
        }
        p->status=BEAM_PROCESS_READY; CHECK(beam_bif_group_leader_0(p,p->reg,NULL)==dead);
        p->reg[0]=pids[0]; p->reg[1]=pids[0]; CHECK(beam_bif_group_leader_2(p,p->reg,NULL)==am_true);
        puts("CORE_GROUP_LEADER_OK real_root_pid=true dead_leader=true precharged_assignment=true no_allocations=true namespace_isolation=true");
    }
    {
        Uint old_flags=p->flags; p->flags|=F_TIMO;
        for(unsigned credit=0;credit<=1;++credit) {
            BeamWorkBudget *budget=beam_work_budget_create(world[0]); CHECK(budget);
            budget->limit=budget->remaining=credit;
            p->reg[0]=am_trap_exit; p->reg[1]=am_true; p->status=BEAM_PROCESS_READY; p->freason=BEAM_EXC_NULL;
            size_t calls=memory.host_calls; beam_work_domain_borrow(domain,budget);
            Eterm result=beam_bif_process_flag_2(p,p->reg,NULL);
            if(!credit) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && !(p->flags&F_TRAP_EXIT) && p->freason==BEAM_EXC_NULL);
            else CHECK(result==am_false && (p->flags&F_TRAP_EXIT) && !budget->remaining);
            CHECK(memory.host_calls==calls && (p->flags&F_TIMO) && !(processes[1]->flags&F_TRAP_EXIT));
            beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
            beam_work_budget_release(budget);
        }
        p->status=BEAM_PROCESS_READY; p->reg[0]=am_trap_exit; p->reg[1]=NIL;
        CHECK(is_non_value(beam_bif_process_flag_2(p,p->reg,NULL)) && p->freason==BEAM_EXC_BADARG && (p->flags&F_TRAP_EXIT));
        p->freason=BEAM_EXC_NULL; p->reg[0]=am_priority; p->reg[1]=am_high;
        CHECK(is_non_value(beam_bif_process_flag_2(p,p->reg,NULL)) && p->status==BEAM_PROCESS_REFUSED && p->freason==BEAM_EXC_NULL);
        p->status=BEAM_PROCESS_READY;
        /* Mixed selectors survive a forced moving collection, without reversing
         * order or dropping duplicates. Only immediate settings are borrowed. */
        Eterm selectors=NIL;
        selectors=CONS(p->htop,am_error_handler,selectors); p->htop+=2;
        selectors=CONS(p->htop,am_trap_exit,selectors); p->htop+=2;
        selectors=CONS(p->htop,am_trap_exit,selectors); p->htop+=2;
        p->reg[0]=pids[0]; p->reg[1]=selectors;
        while(p->htop<p->stop-1) *p->htop++=NIL;
        size_t collections=p->collections;
        Eterm info=beam_bif_process_info_2(p,p->reg,NULL);
        CHECK(is_list(info) && p->collections>collections);
        const Eterm keys[]={am_trap_exit,am_trap_exit,am_error_handler};
        for(size_t i=0;i<3;++i) {
            CHECK(is_list(info)); Eterm tuple=CAR(list_val(info)); CHECK(is_tuple(tuple));
            CHECK(arityval(tuple_val(tuple)[0])==2 && tuple_val(tuple)[1]==keys[i]);
            CHECK(tuple_val(tuple)[2]==(i==2?am_error_handler:am_true)); info=CDR(list_val(info));
        }
        CHECK(is_nil(info)); p->reg[0]=am_trap_exit; p->reg[1]=am_false;
        CHECK(beam_bif_process_flag_2(p,p->reg,NULL)==am_true && p->flags==(old_flags|F_TIMO)); p->flags=old_flags;
        puts("CORE_PROCESS_FLAG_OK precharged=true no_allocation=true peer_isolation=true preserves_other_flags=true badarg=true unsupported_refused=true moving_info_selectors=true");
    }
    for(unsigned removing=0;removing<2;++removing) for(unsigned credit=0;credit<4;++credit) {
        BeamWorkBudget *budget=beam_work_budget_create(world[0]); CHECK(budget);
        budget->limit=budget->remaining=credit;
        p->reg[0]=am_true; p->status=BEAM_PROCESS_READY; p->freason=BEAM_EXC_NULL; p->fvalue=make_small(99);
        size_t calls=memory.host_calls;
        beam_work_domain_borrow(domain,budget);
        Eterm result=removing?beam_bif_unregister_1(p,p->reg,NULL):beam_bif_whereis_1(p,p->reg,NULL);
        if(credit<2) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL && p->fvalue==make_small(99));
        else CHECK(result==(removing?am_true:pids[0]) && budget->remaining==credit-2);
        CHECK(memory.host_calls==calls);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        beam_work_budget_release(budget); p->status=BEAM_PROCESS_READY;
        Uint cost=0;
        if(removing && credit>=2) {
            CHECK(!beam_registry_lookup(world[0]->space,am_true,&cost));
            CHECK(beam_registry_register(p,am_true,pids[0])==BEAM_PROCESS_READY);
        } else CHECK(beam_registry_lookup(world[0]->space,am_true,&cost)==p);
    }
    for(unsigned credit=67;credit<=68;++credit) {
        BeamWorkBudget *budget=beam_work_budget_create(world[0]); CHECK(budget);
        budget->limit=budget->remaining=credit; p->status=BEAM_PROCESS_READY; p->freason=BEAM_EXC_NULL;
        Eterm *top=p->htop; size_t calls=memory.host_calls;
        beam_work_domain_borrow(domain,budget);
        Eterm names=beam_bif_registered_0(p,NULL,NULL);
        if(credit==67) CHECK(is_non_value(names) && p->status==BEAM_PROCESS_WORK_LIMIT && p->htop==top);
        else CHECK(is_list(names) && CAR(list_val(names))==am_true && CDR(list_val(names))==NIL && !budget->remaining);
        CHECK(memory.host_calls==calls);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        beam_work_budget_release(budget);
    }
    p->status=BEAM_PROCESS_READY;
    while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
    Eterm *old_heap=p->heap,*old_top=p->htop; size_t collections=p->collections,live=memory.live;
    memory.fail_host=memory.host_calls+1;
    CHECK(is_non_value(beam_bif_registered_0(p,NULL,NULL)) && p->status==BEAM_PROCESS_NO_MEMORY);
    CHECK(p->heap==old_heap && p->htop==old_top && p->collections==collections && memory.live==live);
    memory.fail_host=0; p->status=BEAM_PROCESS_READY; beam_alloc_domain_begin_operation(domain);
    Eterm names=beam_bif_registered_0(p,NULL,NULL);
    CHECK(p->collections>collections && is_list(names) && CAR(list_val(names))==am_true && CDR(list_val(names))==NIL);
    BeamProcess *extra[2]; Eterm labels[2]={am_false,am_ok},function;
    CHECK(beam_atoms_find(world[0]->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
    for(unsigned i=0;i<2;++i) {
        BeamCodeEntry *entry; Eterm input=NIL,pid;
        CHECK(beam_code_entry_acquire(world[0]->space,p->entry_module->name,function,1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&input,1,64,&extra[i])==BEAM_PROCESS_READY); beam_code_entry_release(entry);
        CHECK(beam_process_identity(extra[i],&pid)==BEAM_PROCESS_READY);
        CHECK(beam_registry_register(extra[i],labels[i],pid)==BEAM_PROCESS_READY);
    }
    names=beam_bif_registered_0(p,NULL,NULL); three_registered_names(names);
    for(unsigned i=0;i<2;++i) beam_process_destroy(extra[i]);
    p->reg[0]=names;
    CHECK(beam_process_collect_live(p,0,1)); three_registered_names(p->reg[0]);
    p->reg[0]=make_small(7); p->freason=BEAM_EXC_NULL;
    CHECK(is_non_value(beam_bif_whereis_1(p,p->reg,NULL)) && p->freason==BEAM_EXC_BADARG);
    p->freason=BEAM_EXC_NULL;
    CHECK(is_non_value(beam_bif_unregister_1(p,p->reg,NULL)) && p->freason==BEAM_EXC_BADARG);
    p->reg[0]=am_undefined;
    CHECK(beam_bif_whereis_1(p,p->reg,NULL)==am_undefined);
    p->reg[0]=am_true;
    CHECK(beam_bif_unregister_1(p,p->reg,NULL)==am_true);
    CHECK(beam_bif_whereis_1(p,p->reg,NULL)==am_undefined);
    CHECK(beam_bif_registered_0(p,NULL,NULL)==NIL);
    p->freason=BEAM_EXC_NULL;
    CHECK(is_non_value(beam_bif_unregister_1(p,p->reg,NULL)) && p->freason==BEAM_EXC_BADARG);
    processes[1]->reg[0]=am_true;
    CHECK(beam_bif_whereis_1(processes[1],processes[1]->reg,NULL)==pids[1]);
    names=beam_bif_registered_0(processes[1],NULL,NULL);
    CHECK(is_list(names) && CAR(list_val(names))==am_true && CDR(list_val(names))==NIL);
    for(unsigned i=0;i<2;++i) beam_process_destroy(processes[i]);
    beam_engine_leave(engine);
    for(unsigned i=0;i<2;++i) beam_world_release(world[i]);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    CHECK(!memory.live && !memory.bytes);
    puts("CORE_REGISTRY_QUERY_OK local_names=true absent=true invalid=true exact_work=true denial_before_removal=true lookup_remove_allocation_free=true enumeration_gc=true snapshot_lifetime=true peer_isolation=true");
}
typedef enum { QUEUED, RESUMED, WAITING } CancelState;
static void await_parked(BeamCall *call,uint64_t initial_credit)
{
    const struct timespec delay={0,1000000};
    for(unsigned i=0;i<5000;++i) {
        BeamTaskObservation observation=beam_task_observe(call->task);
        beam_engine_enter(call->world->engine);
        CHECK(call->status==BEAM_WORLD_PENDING);
        int progressed=call->budget->remaining<initial_credit;
        beam_engine_leave(call->world->engine);
        CHECK(observation.status==BEAM_TASK_PENDING);
        if(progressed && observation.waiting) return;
        nanosleep(&delay,NULL);
    }
    CHECK(0);
}
static void await_closed_world(BeamWorld *world)
{
    const struct timespec delay={0,1000000};
    for(unsigned i=0;i<5000;++i) {
        beam_engine_enter(world->engine);
        CHECK(world->phase==BEAM_WORLD_STOPPING || world->phase==BEAM_WORLD_RECLAIMED);
        int done=world->phase==BEAM_WORLD_RECLAIMED;
        beam_engine_leave(world->engine);
        if(done) return;
        nanosleep(&delay,NULL);
    }
    CHECK(0);
}
static void cancellation_states(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *peer;
    BeamCall *call; BeamBytesView value;
    CHECK(beam_world_create(engine,&peer)==BEAM_WORLD_OK && beam_world_load(peer,code)==BEAM_WORLD_OK);
    CHECK(beam_world_start(peer,text("async_slice"),text("identity"),text("peer"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    beam_engine_enter(engine); size_t live=m.live,bytes=m.bytes; beam_engine_leave(engine);
    for(unsigned round=0;round<8;++round) for(CancelState state=QUEUED;state<=WAITING;++state)
    for(unsigned stopping=0;stopping<2;++stopping) {
        BeamWorld *world; BeamCall *root; BeamReclamation *receipt=NULL;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
        const char *function=state==QUEUED?"identity":state==RESUMED?"runnable":"park";
        beam_engine_enter(engine);
        CHECK(beam_world_start_locked(world,text("async_slice"),text(function),text("retained"),&root)==BEAM_WORLD_OK);
        uint64_t credit=root->budget->remaining;
        CHECK(root->status==BEAM_WORLD_PENDING && world->phase==BEAM_WORLD_RUNNING);
        if(state==QUEUED) {
            /* The worker cannot dispatch between publication and this operation. */
            if(stopping) CHECK(beam_world_stop_locked(world,&receipt)==BEAM_WORLD_OK);
            else CHECK(beam_call_cancel_locked(root)==BEAM_WORLD_OK);
            CHECK(root->status==BEAM_WORLD_CANCELLED);
        }
        beam_engine_leave(engine);
        if(state!=QUEUED) {
            await_parked(root,credit);
            CHECK(beam_call_consume(root)==BEAM_WORLD_PENDING);
            if(state==RESUMED) {
                beam_engine_enter(engine);
                Eterm name,resume; Uint cost=0;
                CHECK(beam_atoms_find(world->space->atoms,"lifecycle_ready",15,&name)==BEAM_ATOM_OK);
                CHECK(beam_atoms_find(world->space->atoms,"resume",6,&resume)==BEAM_ATOM_OK);
                BeamProcess *p=beam_registry_lookup(world->space,name,&cost);
                CHECK(p && p->waiting && p->work_active==root->budget);
                /* A real message makes an already-executed continuation
                 * runnable. Hold the dispatch boundary through cancellation;
                 * never race the normal work limit against host scheduling. */
                beam_work_domain_borrow(&world->domain,root->budget);
                BeamMessage *message; Uint delivery_cost=0;
                CHECK(beam_message_create(world->space,resume,&message,&delivery_cost)==BEAM_PROCESS_READY);
                message->m[2]=p->identity.id;
                CHECK(beam_work_domain_charge(&world->domain,1));
                CHECK(beam_message_deliver(p,message)==BEAM_PROCESS_READY);
                beam_work_domain_borrow(&world->domain,NULL);
                CHECK(!p->waiting && p->messages.mq_len==1 && root->status==BEAM_WORLD_PENDING);
                CHECK(beam_message_deliver(p,message)==BEAM_PROCESS_INVALID && p->messages.mq_len==1);
                if(stopping) CHECK(beam_world_stop_locked(world,&receipt)==BEAM_WORLD_OK);
                else CHECK(beam_call_cancel_locked(root)==BEAM_WORLD_OK);
                beam_engine_leave(engine);
            } else {
                if(stopping) CHECK(beam_world_stop(world,&receipt)==BEAM_WORLD_OK);
                else CHECK(beam_call_cancel(root)==BEAM_WORLD_OK);
            }
        }
        CHECK(beam_call_cancel(root)==BEAM_WORLD_INVALID_STATE);
        if(!stopping && state!=RESUMED) {
            CHECK(beam_world_call(world,text("async_slice"),text("identity"),text("reuse"),&call)==BEAM_WORLD_OK);
            CHECK(await_call(call,&value)==BEAM_WORLD_OK && value.size==5 && !memcmp(value.data,"reuse",5));
            expect(call,BEAM_WORLD_OK);
            CHECK(beam_world_stop(world,&receipt)==BEAM_WORLD_OK);
        }
        if(receipt) { reclaimed(receipt); beam_reclamation_release(receipt); }
        else {
            /* Registration escaped this family; cancellation must close the
             * namespace rather than promise private-call reuse. */
            CHECK(beam_world_call(world,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_CLOSED && !call);
            await_closed_world(world);
        }
        BeamWorldResourceUsage usage;
        CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK && usage.closed && !world->space);
        expect(root,BEAM_WORLD_CANCELLED);
        CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK && !usage.current);
        beam_world_release(world);
        CHECK(beam_world_call(peer,text("async_slice"),text("identity"),text("peer"),&call)==BEAM_WORLD_OK);
        CHECK(await_call(call,&value)==BEAM_WORLD_OK && value.size==4 && !memcmp(value.data,"peer",4));
        expect(call,BEAM_WORLD_OK); balanced(engine,&m,live,bytes);
    }
    beam_world_release(peer); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    CHECK(!m.live && !m.bytes);
    puts("CORE_WORLD_CANCEL_STATES_OK queued=true started_runnable=true waiting=true cancel_and_stop=true rounds=48 default_limits=true peer_survives=true exact_balance=true");
}
static void physical_release(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world,*peer;
    BeamCall *call; BeamReclamation *reclamation; size_t live,bytes,control_size;
    CHECK(beam_world_create(engine,&peer)==BEAM_WORLD_OK && beam_world_load(peer,code)==BEAM_WORLD_OK);
    CHECK(beam_world_start(peer,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    beam_engine_enter(engine); live=m.live; bytes=m.bytes; beam_engine_leave(engine);
    m.capture_next=1; CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK); control_size=m.capture_size;
    CHECK(beam_world_load(world,code)==BEAM_WORLD_OK);
    CHECK(beam_world_start(world,text("async_slice"),text("identity"),text("copied"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK); CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK);
    reclaimed(reclamation); beam_reclamation_release(reclamation);
    /* Exactly one closed world control remains, not a deferred code/heap arena. */
    balanced(engine,&m,live+1,bytes+control_size);
    CHECK(beam_world_call(peer,text("async_slice"),text("identity"),empty,&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK); beam_world_release(world); balanced(engine,&m,live,bytes);
    beam_world_release(peer); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    CHECK(!m.live && !m.bytes);
    puts("CORE_WORLD_RECLAMATION_OK exact_vm_release=true only_closed_control_retained=true peer_survives=true");
}
static void pending_owner_drop(BeamBytesView code)
{
    size_t i;
    for(i=0;i<32;++i) {
        Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world;
        BeamCall *call; BeamReclamation *reclamation;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
        CHECK(beam_world_start(world,text("async_slice"),text("identity"),text("orphan"),&call)==BEAM_WORLD_OK);
        beam_call_release(call); CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK);
        /* Owner drop can overlap worker-side orphan completion/code retirement. */
        beam_engine_release(engine); reclaimed(reclamation);
        beam_world_release(world); beam_reclamation_release(reclamation);
        CHECK(!m.live && !m.bytes);
    }
    puts("CORE_WORLD_OWNER_DROP_OK pending_retirement=true orphan_completion=true repeat=32");
}
static void spawned_children(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world; BeamCall *call;
    CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
    CHECK(beam_world_start(world,text("fun_slice"),text("echo"),text("worker"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    CHECK(beam_world_call(world,text("fun_slice"),text("spawn_finite"),text("guest"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    CHECK(beam_world_call(world,text("fun_slice"),text("send_self"),text("owned message"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    beam_engine_enter(engine); CHECK(!world->space->messages); beam_engine_leave(engine);
    CHECK(beam_world_call(world,text("fun_slice"),text("send_badarg"),text("not a pid"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_EXCEPTION);
    CHECK(beam_world_call(world,text("fun_slice"),text("spawn_badarg"),text("not an atom"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_EXCEPTION);
    CHECK(beam_world_call(world,text("fun_slice"),text("spawn_refused"),text("not a fun"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_EXECUTION_REFUSED);
    /* Fault every worker allocation before the first successful complete
     * spawn. The parent reports infrastructure OOM, never a guest badarg;
     * neither failed child preparation nor parent exit leaves PID membership. */
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text("spawn_finite"),text("faulted guest"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        beam_engine_enter(engine); m.fail_worker=0; beam_engine_leave(engine);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_OK); expect(call,status);
        const struct timespec delay={0,1000000}; size_t spins;
        for(spins=0;spins<5000;++spins) {
            beam_engine_enter(engine); size_t members=beam_pid_count(world->space->pids); beam_engine_leave(engine);
            if(!members) break; nanosleep(&delay,NULL);
        }
        CHECK(spins<5000);
        if(status==BEAM_WORLD_OK) break;
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text("send_self"),text("faulted message"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        beam_engine_enter(engine); m.fail_worker=0;
        CHECK(!world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_OK); expect(call,status);
        if(status==BEAM_WORLD_OK) break;
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text("receive_self"),text("copied closure"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        beam_engine_enter(engine); m.fail_worker=0;
        CHECK(!world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
        if(status!=BEAM_WORLD_NO_MEMORY && status!=BEAM_WORLD_OK) fprintf(stderr,"receive prefix=%zu status=%d\n",prefix,status);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_OK); expect(call,status);
        if(status==BEAM_WORLD_OK) break;
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text("named_self"),text("registered reply"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        if(status==BEAM_WORLD_OK) CHECK(result.size==16 && !memcmp(result.data,"registered reply",16));
        beam_engine_enter(engine); m.fail_worker=0;
        CHECK(!world->space->registry && !world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_OK); expect(call,status);
        if(status==BEAM_WORLD_OK) break;
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text("marked_request"),text("marked reply"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        if(status==BEAM_WORLD_OK) CHECK(result.size==12 && !memcmp(result.data,"marked reply",12));
        beam_engine_enter(engine); m.fail_worker=0;
        CHECK(!world->space->registry && !world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_OK); expect(call,status);
        if(status==BEAM_WORLD_OK) break;
    }
    const char *monitored[]={"monitored_normal","monitored_kill","monitored_flush","monitored_error","monitored_error_info","monitored_bif_error","monitored_error_call","monitored_empty_info"};
    for(size_t i=0;i<sizeof(monitored)/sizeof(monitored[0]);++i) for(size_t prefix=1;;++prefix) {
        CHECK(prefix<300);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text(monitored[i]),text("monitored reply"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        if(status==BEAM_WORLD_OK) CHECK(result.size==15 && !memcmp(result.data,"monitored reply",15));
        beam_engine_enter(engine); m.fail_worker=0;
        CHECK(!world->space->registry && !world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_OK); expect(call,status);
        if(status==BEAM_WORLD_OK) break;
    }
    puts("CORE_WORLD_MONITOR_ERRORS_OK real_mfa_args=true saved_continuations=true error_info=true capture_prefix_rollback=true no_line_info=true");
    const char *errors[]={"named_duplicate","missing_name","guest_error"};
    for(size_t i=0;i<sizeof(errors)/sizeof(errors[0]);++i) {
        CHECK(beam_world_call(world,text("fun_slice"),text(errors[i]),text("reason"),&call)==BEAM_WORLD_OK);
        expect(call,BEAM_WORLD_EXCEPTION);
        beam_engine_enter(engine); CHECK(!world->space->registry && !world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100);
        beam_engine_enter(engine); m.fail_worker=m.worker_calls+prefix; beam_engine_leave(engine);
        CHECK(beam_world_call(world,text("fun_slice"),text("guest_error_info"),text("native error metadata"),&call)==BEAM_WORLD_OK);
        BeamBytesView result; BeamWorldStatus status=await_call(call,&result);
        beam_engine_enter(engine); m.fail_worker=0;
        CHECK(!world->space->registry && !world->space->messages && !beam_pid_count(world->space->pids)); beam_engine_leave(engine);
        CHECK(status==BEAM_WORLD_NO_MEMORY || status==BEAM_WORLD_EXCEPTION); expect(call,status);
        if(status==BEAM_WORLD_EXCEPTION) break;
    }
    /* The private task seam below still tests preparation from a retained
     * worker-produced result. Actual guest spawn above uses the owning world. */
    const char *factories[]={"process_factory","process_nested","process_loop"};
    for(size_t kind=0;kind<3;++kind) {
        BeamCodeEntry *entry; BeamTask *source;
        beam_engine_enter(engine);
        Eterm module,function;
        CHECK(beam_atoms_find(world->space->atoms,"fun_slice",9,&module)==BEAM_ATOM_OK);
        CHECK(beam_atoms_find(world->space->atoms,factories[kind],strlen(factories[kind]),&function)==BEAM_ATOM_OK);
        CHECK(beam_code_entry_acquire(world->space,module,function,1,&entry)==BEAM_CODE_OK);
        beam_engine_leave(engine);
        CHECK(beam_task_create_binary(engine,entry,"captured",8,&source)==BEAM_ENGINE_OK);
        const struct timespec delay={0,1000000}; size_t spins=0;
        while(beam_task_status(source)==BEAM_TASK_PENDING && ++spins<5000) nanosleep(&delay,NULL);
        CHECK(beam_task_status(source)==BEAM_TASK_DONE);
        beam_engine_enter(engine);
        size_t live=m.live,bytes=m.bytes,members=beam_pid_count(world->space->pids);
        Eterm pid;
        for(size_t prefix=1;;++prefix) {
            CHECK(prefix<100); m.fail_host=m.host_calls+prefix;
            BeamProcessStatus status=beam_task_spawn_result_locked(world,source,&pid); m.fail_host=0;
            if(status==BEAM_PROCESS_READY) break;
            CHECK(status==BEAM_PROCESS_NO_MEMORY && is_non_value(pid));
            CHECK(m.live==live && m.bytes==bytes && beam_pid_count(world->space->pids)==members);
        }
        CHECK(beam_pid_lookup(world->space->pids,pid));
        beam_task_release_locked(source); beam_code_entry_release(entry); // source heap cannot be borrowed
        beam_engine_leave(engine);
        if(kind<2) {
            for(spins=0;spins<5000;++spins) {
                beam_engine_enter(engine); int exited=!beam_pid_lookup(world->space->pids,pid); beam_engine_leave(engine);
                if(exited) break; nanosleep(&delay,NULL);
            }
            CHECK(spins<5000);
        } else {
            nanosleep(&delay,NULL); beam_engine_enter(engine);
            CHECK(beam_pid_lookup(world->space->pids,pid)); beam_engine_leave(engine);
            CHECK(beam_world_call(world,text("fun_slice"),text("nested"),text("peer"),&call)==BEAM_WORLD_OK);
            expect(call,BEAM_WORLD_OK); // persistent child does not prevent another runnable process
        }
    }
    CHECK(beam_world_call(world,text("fun_slice"),text("receive_roundtrip"),text("noise"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    CHECK(beam_world_call(world,text("fun_slice"),text("receive_timeout"),text("timed out"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    CHECK(beam_world_call(world,text("fun_slice"),text("spawn_loop"),text("guest loop"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    beam_engine_enter(engine); CHECK(beam_pid_count(world->space->pids)==3); beam_engine_leave(engine);
    CHECK(beam_world_call(world,text("fun_slice"),text("send_child"),text("child message"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    beam_engine_enter(engine);
    CHECK(beam_pid_count(world->space->pids)==4 && world->space->messages==1);
    beam_engine_leave(engine);
    CHECK(beam_world_call(world,text("fun_slice"),text("nested"),text("progress"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    BeamReclamation *r; CHECK(beam_world_stop(world,&r)==BEAM_WORLD_OK); reclaimed(r);
    beam_reclamation_release(r); beam_world_release(world); beam_engine_release(engine);
    CHECK(!m.live && !m.bytes && m.worker_calls);
    puts("CORE_WORLD_CHILDREN_OK worker_execution=true prepared_before_runnable=true child_outlives_source=true stop_drains_children=true");
}
static BeamCall *probe_call(BeamWorld *world,const char *function,const char *input,const char *wanted)
{
    BeamCall *call; BeamBytesView result;
    CHECK(beam_world_call(world,text("probe"),text(function),text(input),&call)==BEAM_WORLD_OK);
    CHECK(await_call(call,&result)==BEAM_WORLD_OK);
    CHECK(result.size==strlen(wanted) && !memcmp(result.data,wanted,result.size));
    return call;
}
static void probe_boot(BeamWorld *world,const char *wanted)
{
    BeamCall *call; BeamBytesView result;
    CHECK(beam_world_start(world,text("probe"),text("boot"),text(""),&call)==BEAM_WORLD_OK);
    CHECK(await_call(call,&result)==BEAM_WORLD_OK);
    CHECK(result.size==strlen(wanted) && !memcmp(result.data,wanted,result.size)); expect(call,BEAM_WORLD_OK);
}
static void stateful_probes(BeamBytesView a_code,BeamBytesView b_code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *peer;
    CHECK(beam_world_create(engine,&peer)==BEAM_WORLD_OK && beam_world_load(peer,b_code)==BEAM_WORLD_OK);
    probe_boot(peer,"B:ready");
    size_t prefix;
    /* Real monitored boot, including copied closure, register, ready receive,
     * demonitor and result allocation. Every worker allocation prefix starts a
     * fresh A world; a waiting B actor remains live on the same worker. */
    for(prefix=1;;++prefix) {
        CHECK(prefix<500); BeamWorld *world; BeamCall *call; BeamBytesView result;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,a_code)==BEAM_WORLD_OK);
        beam_engine_enter(engine); size_t before=m.worker_calls; m.fail_worker=before+prefix; beam_engine_leave(engine);
        CHECK(beam_world_start(world,text("probe"),text("boot"),text(""),&call)==BEAM_WORLD_OK);
        BeamWorldStatus status=await_call(call,&result);
        if(status!=BEAM_WORLD_OK && status!=BEAM_WORLD_NO_MEMORY) fprintf(stderr,"stateful boot prefix=%zu status=%d\n",prefix,status);
        CHECK(status==BEAM_WORLD_OK || status==BEAM_WORLD_NO_MEMORY);
        if(status==BEAM_WORLD_OK) CHECK(result.size==7 && !memcmp(result.data,"A:ready",7));
        beam_engine_enter(engine); size_t allocations=m.worker_calls-before; m.fail_worker=0; beam_engine_leave(engine);
        expect(call,status);
        if(status==BEAM_WORLD_OK) expect(probe_call(world,"request","read","A:0"),BEAM_WORLD_OK);
        BeamReclamation *r; CHECK(beam_world_stop(world,&r)==BEAM_WORLD_OK); reclaimed(r);
        CHECK(!world->space); beam_reclamation_release(r); beam_world_release(world);
        expect(probe_call(peer,"request","read","B:0"),BEAM_WORLD_OK);
        if(status==BEAM_WORLD_OK && prefix>allocations) break;
    }
    for(unsigned round=0;round<32;++round) {
        BeamWorld *world; BeamCall *retained; BeamBytesView detached;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,a_code)==BEAM_WORLD_OK);
        probe_boot(world,"A:ready");
        for(unsigned count=1;count<=64;++count) {
            char reply[32]; CHECK(snprintf(reply,sizeof(reply),"A:%u",count)>0);
            expect(probe_call(world,"request","next",reply),BEAM_WORLD_OK);
            expect(probe_call(world,"request","read",reply),BEAM_WORLD_OK);
        }
        /* Unchanged boot's exceptional branch: the second child fails real
         * register/2, sends native error DOWN with a trace, and the parent
         * raises bootstrap_failed. The original named actor must survive. */
        BeamCall *duplicate=NULL;
        CHECK(beam_world_call(world,text("probe"),text("boot"),text(""),&duplicate)==BEAM_WORLD_OK);
        expect(duplicate,BEAM_WORLD_EXCEPTION);
        retained=probe_call(world,"request","read","A:64");
        CHECK(beam_call_poll(retained,&detached)==BEAM_WORLD_OK);
        beam_engine_enter(engine);
        CHECK(world->space->registry && beam_pid_count(world->space->pids)==1);
        CHECK(world->space->messages==0);
        Eterm name; Uint cost=0;
        CHECK(beam_atoms_find(world->space->atoms,"probe_state",11,&name)==BEAM_ATOM_OK);
        BeamProcess *actor=beam_registry_lookup(world->space,name,&cost);
        CHECK(actor && actor->collections>0 && actor->waiting);
        beam_engine_leave(engine);
        /* Several correlated invocations are queued when the waiting actor is
         * cancelled. Host reply storage outlives all guest code and heaps. */
        BeamCall *queued[8];
        for(unsigned i=0;i<8;++i) CHECK(beam_world_call(world,text("probe"),text("request"),text("next"),&queued[i])==BEAM_WORLD_OK);
        BeamReclamation *r; CHECK(beam_world_stop(world,&r)==BEAM_WORLD_OK); reclaimed(r);
        CHECK(!world->space && detached.size==4 && !memcmp(detached.data,"A:64",4));
        BeamCall *closed=NULL;
        CHECK(beam_world_call(world,text("probe"),text("request"),text("read"),&closed)==BEAM_WORLD_CLOSED && !closed);
        unsigned seen=0;
        for(unsigned i=0;i<8;++i) {
            BeamBytesView result; BeamWorldStatus status=await_call(queued[i],&result);
            CHECK(status==BEAM_WORLD_OK || status==BEAM_WORLD_CANCELLED);
            if(status==BEAM_WORLD_OK) {
                CHECK(result.size==4 && result.data[0]=='A' && result.data[1]==':');
                CHECK(result.data[2]>='0' && result.data[2]<='9' && result.data[3]>='0' && result.data[3]<='9');
                unsigned value=(result.data[2]-'0')*10+result.data[3]-'0';
                CHECK(value>=65 && value<=72 && !(seen&(1u<<(value-65))));
                seen|=1u<<(value-65);
            }
            expect(queued[i],status);
        }
        expect(retained,BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(world);
        expect(probe_call(peer,"request","read","B:0"),BEAM_WORLD_OK);
    }
    BeamReclamation *r; CHECK(beam_world_stop(peer,&r)==BEAM_WORLD_OK); reclaimed(r);
    beam_reclamation_release(r); beam_world_release(peer);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    CHECK(!m.live && !m.bytes);
    printf("CORE_WORLD_STATEFUL_OK boot_failure_prefixes=%zu churn=32 correlated_calls=4096 duplicate_boot_errors=32 queued_stop=true detached_reply=true peer_survives=true exact_final_balance=true\n",prefix);
}
static void mfa_preparation(BeamWorld *world,Memory *memory)
{
    beam_engine_enter(world->engine);
    Eterm module,identity,function; BeamCodeEntry *entry; BeamProcess *parent;
    CHECK(beam_atoms_find(world->space->atoms,"monitor_slice",13,&module)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(world->space->atoms,"identity",8,&identity)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(world->space->atoms,"mfa_child",9,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module,identity,1,&entry)==BEAM_CODE_OK);
    unsigned char bytes[256]; memset(bytes,0x73,sizeof(bytes));
    CHECK(beam_process_create_binary(entry,bytes,sizeof(bytes),128,&parent)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    Eterm pid; CHECK(beam_process_identity(parent,&pid)==BEAM_PROCESS_READY);
    Eterm binary=parent->reg[0],tuple=TUPLE2(parent->htop,binary,pid); parent->htop+=3;
    Eterm args=CONS(parent->htop,binary,NIL); parent->htop+=2;
    args=CONS(parent->htop,tuple,args); parent->htop+=2;
    args=CONS(parent->htop,binary,args); parent->htop+=2; parent->reg[0]=args;
    BeamSpawnMfa start={module,function,args,3}; BeamAllocDomain *domain=&world->domain;
    size_t live=memory->live,used=memory->bytes,users=parent->entry_module->users;
    Eterm *heap=parent->heap; uint64_t cost=0;
    for(unsigned mode=0;mode<4;++mode) {
        BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
        uint64_t credit=mode==0?1000000:mode==1?cost:mode==2?cost-1:0;
        budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget);
        BeamProcess *child; BeamProcessStatus status=beam_process_create_mfa(parent,&start,64,&child);
        if(mode<2) {
            CHECK(status==BEAM_PROCESS_READY && child);
            if(!mode) { cost=credit-budget->remaining; CHECK(cost>1); }
            else CHECK(!budget->remaining);
        } else CHECK(status==BEAM_PROCESS_WORK_LIMIT && !child);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        if(child) {
            CHECK(beam_process_collect_live(child,0,3));
            BeamBitstringView view; CHECK(beam_bitstring_view(child->reg[0],&view));
            CHECK(view.bit_size==sizeof(bytes)*8 && !memcmp(view.data+view.bit_offset/8,bytes,sizeof(bytes)));
            CHECK(is_tuple(child->reg[1]) && tuple_val(child->reg[1])[2]==pid);
            beam_process_destroy(child);
        }
        beam_work_budget_release(budget);
        CHECK(memory->live==live && memory->bytes==used && parent->entry_module->users==users);
        CHECK(parent->heap==heap && parent->reg[0]==args && !parent->collections);
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100); size_t before=memory->host_calls; memory->fail_host=before+prefix;
        BeamProcess *child; BeamProcessStatus status=beam_process_create_mfa(parent,&start,64,&child); memory->fail_host=0;
        CHECK(status==BEAM_PROCESS_READY || (status==BEAM_PROCESS_NO_MEMORY && !child));
        if(child) beam_process_destroy(child);
        CHECK(memory->live==live && memory->bytes==used && parent->entry_module->users==users);
        beam_alloc_domain_begin_operation(domain);
        if(status==BEAM_PROCESS_READY && prefix>memory->host_calls-before) break;
    }
    size_t limit=domain->limit; domain->limit=domain->current;
    BeamProcess *child; CHECK(beam_process_create_mfa(parent,&start,64,&child)==BEAM_PROCESS_LIMIT && !child);
    domain->limit=limit; beam_alloc_domain_begin_operation(domain);
    CHECK(memory->live==live && memory->bytes==used && parent->entry_module->users==users);
    CHECK(beam_process_create_mfa(parent,&start,64,&child)==BEAM_PROCESS_READY);
    beam_process_destroy(parent); /* physical allocator poisons its released heap */
    CHECK(beam_process_collect_live(child,0,3));
    BeamBitstringView surviving; CHECK(beam_bitstring_view(child->reg[0],&surviving));
    CHECK(surviving.bit_size==sizeof(bytes)*8 && !memcmp(surviving.data+surviving.bit_offset/8,bytes,sizeof(bytes)));
    CHECK(is_tuple(child->reg[1]) && tuple_val(child->reg[1])[2]==pid);
    beam_process_destroy(child); beam_engine_leave(world->engine);
    puts("CORE_MFA_PREPARATION_OK exact_credit=true one_below=true zero=true allocation_prefixes=true memory_limit=true moving_child_roots=true borrowed_parent_stable=true balanced_leases=true");
}
static void exit_signal_ownership(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world;
    CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
    beam_engine_enter(engine);
    Eterm module,function; BeamCodeEntry *entry; BeamProcess *sender,*receiver; Eterm input=NIL,from;
    CHECK(beam_atoms_find(world->space->atoms,"async_slice",11,&module)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(world->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module,function,1,&entry)==BEAM_CODE_OK);
    unsigned char bytes[256]; memset(bytes,0x92,sizeof(bytes));
    CHECK(beam_process_create_binary(entry,bytes,sizeof(bytes),128,&sender)==BEAM_PROCESS_READY);
    CHECK(beam_process_create(entry,&input,1,64,&receiver)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    CHECK(beam_process_identity(sender,&from)==BEAM_PROCESS_READY);
    Eterm reason=TUPLE2(sender->htop,sender->reg[0],make_small(42)); sender->htop+=3; sender->reg[0]=reason;
    size_t live=m.live,used=m.bytes; uint64_t cost=0; BeamAllocDomain *domain=&world->domain;
    for(unsigned mode=0;mode<4;++mode) {
        BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
        uint64_t credit=mode==0?1000000:mode==1?cost:mode==2?cost-1:0;
        budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget); receiver->waiting=1;
        BeamProcessStatus status=beam_exit_signal_send(sender,receiver,from,reason,BEAM_EXIT_EXPLICIT);
        if(mode<2) {
            CHECK(status==BEAM_PROCESS_READY && receiver->exit_signal && !receiver->waiting);
            if(!mode) { cost=credit-budget->remaining; CHECK(cost>1); } else CHECK(!budget->remaining);
            beam_message_destroy(receiver->exit_signal); receiver->exit_signal=NULL;
        } else CHECK(status==BEAM_PROCESS_WORK_LIMIT && !receiver->exit_signal && receiver->waiting);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        beam_work_budget_release(budget); CHECK(m.live==live && m.bytes==used && sender->reg[0]==reason && !sender->collections);
    }
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<100); size_t before=m.host_calls; m.fail_host=before+prefix; receiver->waiting=1;
        BeamProcessStatus status=beam_exit_signal_send(sender,receiver,from,reason,BEAM_EXIT_EXPLICIT); m.fail_host=0;
        if(status==BEAM_PROCESS_READY) { CHECK(receiver->exit_signal); beam_message_destroy(receiver->exit_signal); receiver->exit_signal=NULL; }
        else CHECK(status==BEAM_PROCESS_NO_MEMORY && !receiver->exit_signal && receiver->waiting);
        CHECK(m.live==live && m.bytes==used); beam_alloc_domain_begin_operation(domain);
        if(status==BEAM_PROCESS_READY && prefix>m.host_calls-before) break;
    }
    size_t limit=domain->limit; domain->limit=domain->current; receiver->waiting=1;
    CHECK(beam_exit_signal_send(sender,receiver,from,reason,BEAM_EXIT_EXPLICIT)==BEAM_PROCESS_LIMIT && !receiver->exit_signal && receiver->waiting);
    domain->limit=limit; beam_alloc_domain_begin_operation(domain);
    BeamWorkBudget *source=beam_work_budget_create(world),*target=beam_work_budget_create(world); CHECK(source && target);
    BeamWorkProcessLease lease; CHECK(beam_work_process_prepare(source,&lease)==BEAM_ALLOC_OK); beam_work_process_publish(sender,&lease);
    CHECK(beam_work_process_prepare(target,&lease)==BEAM_ALLOC_OK); beam_work_process_publish(receiver,&lease);
    beam_work_domain_borrow(domain,target);
    BeamMessage *candidate; Uint units;
    CHECK(beam_message_create(world->space,am_true,&candidate,&units)==BEAM_PROCESS_READY);
    CHECK(beam_message_queue_append(&receiver->messages,candidate)==BEAM_PROCESS_READY && beam_work_receive_begin(receiver,candidate));
    beam_work_domain_borrow(domain,source);
    CHECK(beam_exit_signal_send(sender,receiver,from,reason,BEAM_EXIT_EXPLICIT)==BEAM_PROCESS_READY);
    beam_process_destroy(sender); /* allocator poisons the original reason heap */
    while(receiver->htop<receiver->stop-S_RESERVED) *receiver->htop++=NIL;
    uint64_t source_before=source->remaining,target_before=target->remaining;
    beam_work_domain_borrow(domain,receiver->work_active);
    CHECK(beam_exit_signal_receive(receiver)==BEAM_PROCESS_EXCEPTION && receiver->freason==BEAM_EXC_EXIT);
    CHECK(!receiver->exit_signal && !receiver->work_candidate && receiver->work_active==source && receiver->work_birth==target);
    CHECK(source->remaining<source_before && target->remaining==target_before && receiver->collections);
    CHECK(is_tuple(receiver->exception_value) && tuple_val(receiver->exception_value)[2]==make_small(42));
    BeamBitstringView view; CHECK(beam_bitstring_view(tuple_val(receiver->exception_value)[1],&view));
    CHECK(view.bit_size==sizeof(bytes)*8 && !memcmp(view.data+view.bit_offset/8,bytes,sizeof(bytes)));
    beam_work_domain_borrow(domain,NULL); beam_process_destroy(receiver); beam_work_budget_release(source); beam_work_budget_release(target);
    beam_engine_leave(engine); beam_world_release(world);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    puts("CORE_EXIT_SIGNAL_OK transaction=true allocation_prefixes=true memory_limit=true exact_work=true sender_causal=true interrupted_receive=true sender_heap_released=true moving_reason=true reclaimed=true");
}
static void link_resources(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *world;
    CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
    beam_engine_enter(engine);
    Eterm module,function,input=NIL,pid,other_pid; BeamCodeEntry *entry; BeamProcess *p,*other;
    CHECK(beam_atoms_find(world->space->atoms,"async_slice",11,&module)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(world->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&input,1,128,&p)==BEAM_PROCESS_READY && beam_process_create(entry,&input,1,64,&other)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry); CHECK(beam_process_identity(p,&pid)==BEAM_PROCESS_READY && beam_process_identity(other,&other_pid)==BEAM_PROCESS_READY);
    BeamAllocDomain *domain=&world->domain; size_t live=m.live,bytes=m.bytes; uint64_t cost=0;
    for(unsigned mode=0;mode<4;++mode) {
        BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
        uint64_t credit=mode==0?1000000:mode==1?cost:mode==2?cost-1:0;
        budget->limit=budget->remaining=credit; p->status=BEAM_PROCESS_READY; p->freason=BEAM_EXC_NULL; p->reg[0]=other_pid;
        beam_work_domain_borrow(domain,budget); Eterm result=beam_bif_link_1(p,p->reg,NULL);
        if(mode<2) {
            CHECK(result==am_true && p->links && other->links);
            if(!mode) { cost=credit-budget->remaining; CHECK(cost>1); } else CHECK(!budget->remaining);
        } else CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && !p->links && !other->links && p->freason==BEAM_EXC_NULL);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        p->status=BEAM_PROCESS_READY; CHECK(beam_bif_unlink_1(p,p->reg,NULL)==am_true);
        beam_work_budget_release(budget); CHECK(!p->links && !other->links && m.live==live && m.bytes==bytes);
    }
    /* Live monitor halves have a deterministic preparation boundary too;
     * scheduling/receive retries must not contaminate exact-credit witnesses. */
    Eterm ref=beam_reference_write(p->htop,123); p->htop+=BEAM_REF_WORDS; uint64_t monitor_cost=0;
    for(unsigned mode=0;mode<4;++mode) {
        BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
        uint64_t credit=mode==0?1000000:mode==1?monitor_cost:mode==2?monitor_cost-1:0;
        budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget);
        BeamMonitor *monitor=NULL; BeamProcessStatus status=beam_monitor_prepare(p,ref,&monitor);
        if(mode<2) {
            CHECK(status==BEAM_PROCESS_READY && monitor && !p->monitors_origin && !other->monitors_target);
            if(!mode) { monitor_cost=credit-budget->remaining; CHECK(monitor_cost>1); } else CHECK(!budget->remaining);
            beam_monitor_publish(monitor,other); CHECK(p->monitors_origin && other->monitors_target);
        } else CHECK(status==BEAM_PROCESS_WORK_LIMIT && !p->monitors_origin && !other->monitors_target);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        beam_monitor_demonitor(p,ref,0); beam_work_budget_release(budget);
        CHECK(!p->monitors_origin && !other->monitors_target && m.live==live && m.bytes==bytes);
    }
    m.fail_host=m.host_calls+1;
    CHECK(is_non_value(beam_bif_link_1(p,p->reg,NULL)) && p->status==BEAM_PROCESS_NO_MEMORY && !p->links && !other->links);
    m.fail_host=0; beam_alloc_domain_begin_operation(domain); p->status=BEAM_PROCESS_READY;
    size_t limit=domain->limit; domain->limit=domain->current;
    CHECK(is_non_value(beam_bif_link_1(p,p->reg,NULL)) && p->status==BEAM_PROCESS_LIMIT && !p->links && !other->links);
    domain->limit=limit; beam_alloc_domain_begin_operation(domain); p->status=BEAM_PROCESS_READY;
    BeamWorkBudget *a=beam_work_budget_create(world),*b=beam_work_budget_create(world); CHECK(a && b);
    BeamWorkProcessLease lease; CHECK(beam_work_process_prepare(a,&lease)==BEAM_ALLOC_OK); beam_work_process_publish(p,&lease);
    CHECK(beam_work_process_prepare(b,&lease)==BEAM_ALLOC_OK); beam_work_process_publish(other,&lease);
    beam_work_domain_borrow(domain,a); CHECK(beam_bif_link_1(p,p->reg,NULL)==am_true && a->escaped && b->escaped);
    size_t calls=m.host_calls; m.fail_host=calls+1;
    CHECK(beam_bif_link_1(p,p->reg,NULL)==am_true);
    other->reg[0]=pid; CHECK(beam_bif_link_1(other,other->reg,NULL)==am_true && m.host_calls==calls); m.fail_host=0;
    size_t count; CHECK(beam_link_count(p,p,&count)==BEAM_PROCESS_READY && count==1);
    CHECK(beam_link_count(p,other,&count)==BEAM_PROCESS_READY && count==1);
    Eterm selectors=CONS(p->htop,am_error_handler,NIL); p->htop+=2;
    selectors=CONS(p->htop,am_links,selectors); p->htop+=2;
    selectors=CONS(p->htop,am_links,selectors); p->htop+=2;
    p->reg[0]=pid; p->reg[1]=selectors;
    while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
    Eterm info=beam_bif_process_info_2(p,p->reg,NULL); CHECK(is_list(info) && p->collections); p->reg[2]=info;
    p->reg[0]=other_pid; CHECK(beam_bif_unlink_1(p,p->reg,NULL)==am_true && !p->links && !other->links);
    beam_work_domain_borrow(domain,NULL); beam_process_destroy(other);
    CHECK(beam_process_collect_live(p,0,3)); info=p->reg[2];
    for(unsigned i=0;i<2;++i) {
        CHECK(is_list(info)); Eterm tuple=CAR(list_val(info)); CHECK(is_tuple(tuple) && tuple_val(tuple)[1]==am_links);
        Eterm list=tuple_val(tuple)[2]; CHECK(is_list(list) && CAR(list_val(list))==other_pid && is_nil(CDR(list_val(list))));
        info=CDR(list_val(info));
    }
    p->reg[0]=other_pid; p->freason=BEAM_EXC_NULL;
    CHECK(is_non_value(beam_bif_link_1(p,p->reg,NULL)) && p->freason==BEAM_EXC_NOPROC && !p->links);
    p->reg[0]=NIL; CHECK(is_non_value(beam_bif_unlink_1(p,p->reg,NULL)) && p->freason==BEAM_EXC_BADARG);
    beam_process_destroy(p); beam_work_budget_release(a); beam_work_budget_release(b); beam_engine_leave(engine);
    beam_world_release(world); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    puts("CORE_LINK_RESOURCES_OK atomic_halves=true exact_work=true no_effect_on_denial=true memory_refusal=true symmetric_duplicates=true cross_family_escape=true moving_snapshots=true dead_identity=true reclaimed=true");
}
static void monitor_allocations(BeamBytesView code)
{
    Memory m={0}; BeamEngine *engine=create(&m); BeamWorld *peer; BeamCall *call;
    CHECK(beam_world_create(engine,&peer)==BEAM_WORLD_OK && beam_world_load(peer,code)==BEAM_WORLD_OK);
    mfa_preparation(peer,&m);
    CHECK(beam_world_start(peer,text("monitor_slice"),text("copy"),text("peer"),&call)==BEAM_WORLD_OK);
    expect(call,BEAM_WORLD_OK);
    beam_engine_enter(engine); size_t live=m.live,bytes=m.bytes; beam_engine_leave(engine);
    const char *functions[]={"copy","named","missing","dead","cancel","mfa","exit_payload","links","unlink_live","link_chain","link_outcomes"};
    size_t tested=0;
    for(size_t f=0;f<sizeof(functions)/sizeof(*functions);++f) for(size_t prefix=1;;++prefix) {
        CHECK(prefix<500); BeamWorld *world; BeamBytesView result;
        CHECK(beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_load(world,code)==BEAM_WORLD_OK);
        beam_engine_enter(engine); size_t before=m.worker_calls; m.fail_worker=before+prefix; beam_engine_leave(engine);
        CHECK(beam_world_start(world,text("monitor_slice"),text(functions[f]),text("monitor"),&call)==BEAM_WORLD_OK);
        BeamWorldStatus status=await_call(call,&result);
        if(status!=BEAM_WORLD_OK && status!=BEAM_WORLD_NO_MEMORY)
            fprintf(stderr,"monitor %s prefix=%zu status=%d\n",functions[f],prefix,status);
        CHECK(status==BEAM_WORLD_OK || status==BEAM_WORLD_NO_MEMORY);
        if(status==BEAM_WORLD_OK) CHECK(result.size==7 && !memcmp(result.data,"monitor",7));
        beam_engine_enter(engine); size_t allocations=m.worker_calls-before; m.fail_worker=0; beam_engine_leave(engine);
        expect(call,status);
        BeamReclamation *receipt; CHECK(beam_world_stop(world,&receipt)==BEAM_WORLD_OK); reclaimed(receipt);
        CHECK(!world->space); beam_reclamation_release(receipt); beam_world_release(world);
        CHECK(beam_world_call(peer,text("monitor_slice"),text("copy"),text("peer"),&call)==BEAM_WORLD_OK);
        CHECK(await_call(call,&result)==BEAM_WORLD_OK && result.size==4 && !memcmp(result.data,"peer",4));
        expect(call,BEAM_WORLD_OK);
        balanced(engine,&m,live,bytes); ++tested;
        if(status==BEAM_WORLD_OK && prefix>allocations) break;
    }
    beam_world_release(peer); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    CHECK(!m.live && !m.bytes);
    printf("CORE_MONITOR_ALLOCATIONS_OK worker_prefixes=%zu real_delivery=true live_named_dead_missing=true demonitor=true peer_survives=true exact_balance=true\n",tested);
}
int main(int argc,char **argv)
{
    construction();
    if(argc>=2) { BeamBytesView code=image(argv[1]); admission_failures(code); execution(code); exit_signal_ownership(code); link_resources(code); registry_queries(code); cancellation_states(code); physical_release(code); pending_owner_drop(code); free((void *)code.data); }
    if(argc>=3) { BeamBytesView code=image(argv[2]); spawned_children(code); free((void *)code.data); }
    if(argc==4) { BeamBytesView code=image(argv[3]); monitor_allocations(code); free((void *)code.data); }
    if(argc==5) {
        BeamBytesView a=image(argv[3]),b=image(argv[4]); stateful_probes(a,b);
        free((void *)a.data); free((void *)b.data);
    }
    CHECK(argc>=1 && argc<=5); return 0;
}
