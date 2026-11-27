/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef enum { SMALL_ARITY, BIG_ARITY, FLOAT_ARITY } ArityKind;
typedef struct { const char *module,*function; Sint arity; ArityKind kind; Eterm expected; } Query;
static Eterm atom(BeamWorld *w,const char *text)
{
    Eterm value; if(!text) return NIL;
    if(beam_atoms_find(w->space->atoms,text,strlen(text),&value)==BEAM_ATOM_OK) return value;
    CHECK(beam_atoms_intern(w->space->atoms,text,strlen(text),&value)==BEAM_ATOM_OK); return value;
}
static BeamCodeModule *load(BeamWorld *w,const char *path)
{
    FILE *f=fopen(path,"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *data=malloc((size_t)size); CHECK(data && fread(data,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamCodeModule *module; BeamBeamError error; CHECK(beam_code_load(w->space,data,(size_t)size,&module,&error)==BEAM_CODE_OK); free(data); return module;
}
static BeamProcess *create(BeamWorld *w,BeamCodeModule *host,Query query)
{
    Eterm module=atom(w,query.module),function=atom(w,query.function),value=NIL;
    BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_code_entry_acquire(w->space,host->name,atom(w,"query"),1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&value,1,512,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    if(query.kind==SMALL_ARITY) value=make_small(query.arity);
    else {
        Eterm *hp=p->htop;
        if(query.kind==BIG_ARITY) { hp[0]=_make_header(1,POS_BIG_SUBTAG); hp[1]=(Uint)1<<60; }
        else { double number=1.0; hp[0]=_make_header(1,FLOAT_SUBTAG); memcpy(hp+1,&number,sizeof(number)); }
        value=make_boxed(hp); p->htop+=2;
    }
    p->reg[0]=TUPLE3(p->htop,module,function,value); p->htop+=4; return p;
}
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus status=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i) status=beam_process_run(p,1,100);
    return status;
}
static void outcome(BeamProcess *p,Query query)
{
    if(is_non_value(query.expected)) CHECK(p->status==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg);
    else CHECK(p->status==BEAM_PROCESS_DONE && beam_process_result(p)==query.expected);
    CHECK(!p->collections && !p->fun_leases);
}
static void enter_bif(BeamProcess *p)
{
    for(unsigned i=0;i<100 && p->i[0]!=op_call_bif_W;++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
    CHECK(p->i[0]==op_call_bif_W);
}
static void *deny(void *context,size_t bytes) { (void)context; (void)bytes; return NULL; }
static void check(BeamWorld *w,BeamCodeModule *host,Query query)
{
    BeamAllocDomain *d=w->space->domain;
    /* Intern query atoms before taking balance snapshots or borrowing budgets. */
    (void)atom(w,query.module); (void)atom(w,query.function);
    size_t baseline=d->current,atoms=beam_atoms_count(w->space->atoms); BeamCodeModule *modules=w->space->modules; Export *exports=w->space->exports;
    BeamProcess *p=create(w,host,query); (void)run(p); outcome(p,query); beam_process_destroy(p);
    for(unsigned mode=0;mode<2;++mode) {
        p=create(w,host,query); enter_bif(p);
        while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
        Eterm before[]={p->reg[0],p->reg[1],p->reg[2]}; Eterm *heap=p->htop;
        BeamSystemAllocator system=d->system; size_t limit=d->limit,live=d->current;
        if(mode) d->system.allocate=deny; else d->limit=live;
        Eterm result=beam_bif_function_exported_3(p,p->reg,NULL);
        CHECK(result==query.expected && !memcmp(before,p->reg,sizeof(before)) && p->htop==heap && d->current==live && !p->collections);
        (void)run(p); outcome(p,query);
        d->system=system; d->limit=limit; beam_process_destroy(p);
    }
    uint64_t required=0;
    for(uint64_t pass=0;pass<=required+1;++pass) {
        p=create(w,host,query); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
        uint64_t credit=pass?pass-1:1000000; budget->remaining=budget->limit=credit; beam_work_domain_borrow(d,budget);
        BeamProcessStatus status=run(p);
        if(!pass) { outcome(p,query); required=credit-budget->remaining; CHECK(required>1 && required<10000); }
        else if(credit<required) CHECK(status==BEAM_PROCESS_WORK_LIMIT);
        else { outcome(p,query); CHECK(!budget->remaining); }
        beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline);
    }
    CHECK(beam_atoms_count(w->space->atoms)==atoms && w->space->modules==modules && w->space->exports==exports);
}
static void close_world(BeamWorld *w)
{
    BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w);
}
int main(int argc,char **argv)
{
    CHECK(argc==3); BeamEngine *engine; BeamWorld *world,*peer;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&world)==BEAM_WORLD_OK && beam_world_create(engine,&peer)==BEAM_WORLD_OK);
    beam_engine_enter(engine);
    BeamCodeModule *host=load(world,argv[1]),*target=load(world,argv[2]),*peer_host=load(peer,argv[1]);
    Query cases[]={
        {"function_exported_slice","identity",1,SMALL_ARITY,am_true},
        {"function_exported_slice","private",1,SMALL_ARITY,am_false},
        {"apply_target","zero",0,SMALL_ARITY,am_true}, {"apply_target","one",1,SMALL_ARITY,am_true},
        {"erlang","abs",1,SMALL_ARITY,am_true}, {"erlang","apply",3,SMALL_ARITY,am_true},
        {"apply_target","missing",1,SMALL_ARITY,am_false}, {"unloaded_probe_module","missing",1,SMALL_ARITY,am_false},
        {"apply_target","one",-1,SMALL_ARITY,am_false}, {"apply_target","one",256,SMALL_ARITY,am_false},
        {"apply_target","one",INT64_C(4294967297),SMALL_ARITY,am_true},
        {"apply_target","one",-INT64_C(4294967295),SMALL_ARITY,am_true},
        {NULL,"one",1,SMALL_ARITY,THE_NON_VALUE}, {"apply_target",NULL,1,SMALL_ARITY,THE_NON_VALUE},
        {"apply_target","one",0,BIG_ARITY,THE_NON_VALUE}, {"apply_target","one",0,FLOAT_ARITY,THE_NON_VALUE}
    };
    for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);++i) { check(world,host,cases[i]); CHECK(!target->users); }
    Query absent={"apply_target","one",1,SMALL_ARITY,am_false}; check(peer,peer_host,absent);
    beam_engine_leave(engine); close_world(peer); close_world(world);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_FUNCTION_EXPORTED_OK published_namespace=true native_instruction=true private_missing=false arity_wrap=true badarg=true allocation_free=true work_prefixes=true no_loading_or_leases=true peer_scope=true balanced=true"); return 0;
}
