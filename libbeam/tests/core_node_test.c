/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "reference.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static BeamCodeModule *load(BeamWorld *w,const char *path)
{
    FILE *f=fopen(path,"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamCodeModule *m; BeamBeamError error; BeamCodeStatus s=beam_code_load(w->space,bytes,(size_t)size,&m,&error);
    if(s!=BEAM_CODE_OK) fprintf(stderr,"node load=%d stage=%s\n",s,error.stage);
    CHECK(s==BEAM_CODE_OK); free(bytes); return m;
}
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,const char *name,Eterm dynamic_function)
{
    Eterm function,input=NIL; BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_atoms_find(w->space->atoms,name,strlen(name),&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,m->name,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&input,1,512,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    if(!strcmp(name,"dynamic")) { p->reg[0]=TUPLE2(p->htop,am_erlang,dynamic_function); p->htop+=3; }
    return p;
}
static BeamProcessStatus run(BeamProcess *p)
{ BeamProcessStatus s=BEAM_PROCESS_READY; for(unsigned i=0;i<1000 && (s==BEAM_PROCESS_READY || s==BEAM_PROCESS_YIELDED);++i) s=beam_process_run(p,1,100); return s; }
static void *deny(void *context,size_t bytes) { (void)context; (void)bytes; return NULL; }
static void check(BeamWorld *w,BeamCodeModule *m,const char *name,Eterm expected)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count,atoms=beam_atoms_count(w->space->atoms);
    BeamCodeModule *modules=w->space->modules; Export *exports=w->space->exports;
    CHECK(w->space->node_name==am_Noname);
    uint64_t required=0;
    for(uint64_t pass=0;pass<=required+1;++pass) {
        BeamProcess *p=create(w,m,name,expected==NIL?am_nodes:am_node); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
        uint64_t credit=pass?pass-1:1000000; budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
        BeamProcessStatus status=run(p);
        if(!pass) { CHECK(status==BEAM_PROCESS_DONE && beam_process_result(p)==expected); required=credit-budget->remaining; CHECK(required>1 && required<10000); }
        else if(credit<required) CHECK(status==BEAM_PROCESS_WORK_LIMIT);
        else CHECK(status==BEAM_PROCESS_DONE && beam_process_result(p)==expected && !budget->remaining);
        beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && d->block_count==blocks);
    }
    BeamProcess *p=create(w,m,name,expected==NIL?am_nodes:am_node); CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==expected);
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE && beam_process_result(p)==expected); beam_process_destroy(p);
    CHECK(d->current==baseline && d->block_count==blocks && beam_atoms_count(w->space->atoms)==atoms);
    CHECK(w->space->modules==modules && w->space->exports==exports);
}
static void primitive(BeamWorld *w,BeamCodeModule *m)
{
    /* Constructing the first real PID lazily owns a namespace table. That
     * retained table is input setup, not an allocation by node/1. */
    BeamProcess *seed=create(w,m,"query",am_node); Eterm id;
    CHECK(beam_process_identity(seed,&id)==BEAM_PROCESS_READY); beam_process_destroy(seed);
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count;
    for(unsigned credit=0;credit<3;++credit) for(unsigned mode=0;mode<2;++mode) for(unsigned peers=0;peers<7;++peers) {
        BeamProcess *p=create(w,m,"query",am_node); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
        if(peers==2) CHECK(beam_process_identity(p,&p->reg[0])==BEAM_PROCESS_READY);
        if(peers==3) { p->reg[0]=beam_reference_write(p->htop,123); p->htop+=BEAM_REF_WORDS; }
        if(peers==4) p->reg[0]=am_true;
        /* A representation-only internal port: no host port is opened. */
        if(peers==5) p->reg[0]=(123u<<_TAG_IMMED1_SIZE)|_TAG_IMMED1_PORT;
        if(peers==6) {
            BeamProcess *dead=create(w,m,"query",am_node);
            CHECK(beam_process_identity(dead,&p->reg[0])==BEAM_PROCESS_READY); beam_process_destroy(dead);
        }
        p->heap_reserved=7; while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL;
        Eterm *top=p->htop; Eterm input=p->reg[0]; size_t live=d->current,atoms=beam_atoms_count(w->space->atoms),limit=d->limit;
        BeamSystemAllocator system=d->system; if(mode) d->system.allocate=deny; else d->limit=live;
        budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
        Eterm result=peers>1?beam_bif_node_1(p,p->reg,NULL):peers?beam_bif_nodes_0(p,NULL,NULL):beam_bif_node_0(p,NULL,NULL);
        if(!credit) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL);
        else if(peers==4) CHECK(is_non_value(result) && p->freason==BEAM_EXC_BADARG && budget->remaining==credit-1);
        else CHECK(result==(peers==1?NIL:am_Noname) && budget->remaining==credit-1);
        CHECK(p->htop==top && p->reg[0]==input && p->heap_reserved==7 && !p->collections && !p->fun_leases);
        CHECK(d->current==live && beam_atoms_count(w->space->atoms)==atoms);
        d->system=system; d->limit=limit; beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && d->block_count==blocks);
    }
}
static void close_world(BeamWorld *w)
{ BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w); }
int main(int argc,char **argv)
{
    CHECK(argc==3); BeamEngine *engine; BeamWorld *w,*peer;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK && beam_world_create(engine,&peer)==BEAM_WORLD_OK);
    beam_engine_enter(engine); BeamCodeModule *host=load(w,argv[1]),*locations=load(w,argv[2]),*other=load(peer,argv[1]);
    primitive(w,host); check(w,host,"guard_node",am_false); check(w,host,"container",am_Noname); check(w,host,"query",am_Noname); check(w,host,"kept",am_Noname); check(w,host,"dynamic",am_Noname);
    check(w,locations,"query",am_Noname); check(w,locations,"query_y",am_Noname);
    check(w,host,"peers",NIL); check(w,host,"kept_peers",NIL); check(w,host,"dynamic",NIL);
    beam_engine_leave(engine); close_world(w);
    beam_engine_enter(engine); primitive(peer,other); check(peer,other,"query",am_Noname); check(peer,other,"peers",NIL); beam_engine_leave(engine); close_world(peer);
    CHECK(beam_world_create(engine,&w)==BEAM_WORLD_OK); beam_engine_enter(engine); host=load(w,argv[1]); check(w,host,"query",am_Noname); check(w,host,"peers",NIL); beam_engine_leave(engine); close_world(w);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_NODE_OK unnamed_state=true actual_calls=true x_y=true dynamic_apply=true allocation_free=true work_prefixes=true gc_survival=true peer_replacement=true balanced=true"); return 0;
}
