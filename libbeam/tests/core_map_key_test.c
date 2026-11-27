/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "flatmap.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static BeamProcess *create(BeamWorld *world,BeamCodeModule *module,const char *name,const Eterm *args,size_t arity)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_atoms_find(world->space->atoms,name,strlen(name),&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module->name,function,arity,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,args,arity,512,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); return p;
}
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus status=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i)
        status=beam_process_run(p,1,100);
    return status;
}
static Eterm atom(BeamWorld *world,const char *name)
{ Eterm value; CHECK(beam_atoms_find(world->space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value; }
static void vectors(BeamWorld *world,BeamCodeModule *module)
{
    const char *names[]={"flat","large","guard_large"};
    for(size_t n=0;n<3;++n) for(unsigned hit=0;hit<2;++hit) {
        Eterm key=make_small(hit?1:99); BeamProcess *p=create(world,module,names[n],&key,1);
        CHECK(run(p)==BEAM_PROCESS_DONE);
        CHECK(beam_process_result(p)==(n==2?atom(world,hit?"yes":"no"):hit?am_true:am_false)); beam_process_destroy(p);
    }
    Eterm value=make_small(123); BeamProcess *p=create(world,module,"empty",&value,1);
    CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==am_false); beam_process_destroy(p);
    p=create(world,module,"badmap",&value,1);
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && is_tuple(p->exception_value));
    CHECK(arityval(*tuple_val(p->exception_value))==2 && tuple_val(p->exception_value)[1]==am_badmap && tuple_val(p->exception_value)[2]==value);
    beam_process_destroy(p);
    p=create(world,module,"cardinality",&value,1);
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && is_tuple(p->exception_value));
    CHECK(arityval(*tuple_val(p->exception_value))==2 && tuple_val(p->exception_value)[1]==am_badmap && tuple_val(p->exception_value)[2]==value);
    beam_process_destroy(p);
    p=create(world,module,"guard_size",&value,1);
    CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==atom(world,"no")); beam_process_destroy(p);
    Eterm args[]={make_small(1),value}; p=create(world,module,"guarded",args,2);
    CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==atom(world,"no")); beam_process_destroy(p);
    /* Binary keys are outside the admitted HAMT hashing profile. Neither
     * body nor guard may convert that limitation into a guest false. */
    for(unsigned guard=0;guard<2;++guard) {
        BeamCodeEntry *entry;
        CHECK(beam_code_entry_acquire(world->space,module->name,atom(world,guard?"guard_large":"large"),1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create_binary(entry,"key",3,512,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
        CHECK(run(p)==BEAM_PROCESS_REFUSED); beam_process_destroy(p);
    }
}
static void *deny(void *context,size_t bytes)
{ (void)context; (void)bytes; return NULL; }
static void allocation_free_lookup(BeamWorld *world,BeamCodeModule *module)
{
    BeamAllocDomain *domain=world->space->domain; size_t baseline=domain->current;
    const struct { const char *name; size_t arity; Eterm expected; } cases[]={
        {"present",2,am_true},{"guarded",2,atom(world,"yes")},{"cardinality",1,make_small(1)}};
    for(size_t operation=0;operation<sizeof(cases)/sizeof(*cases);++operation) {
        for(unsigned mode=0;mode<2;++mode) {
            Eterm args[]={make_small(0),make_small(0)};
            BeamProcess *p=create(world,module,cases[operation].name,args,cases[operation].arity);
            p->reg[1]=make_small(0);
            for(size_t depth=0;depth<40;++depth) for(size_t i=0;i<2;++i) {
                CHECK(p->stop-p->htop>=3);
                p->reg[i]=TUPLE2(p->htop,p->reg[i],make_small(1)); p->htop+=3;
            }
            Eterm keys=TUPLE1(p->htop,p->reg[1]); p->htop+=2;
            Eterm *map=p->htop; map[0]=BEAM_FLATMAP_HEADER; map[1]=1; map[2]=keys; map[3]=am_true;
            p->reg[1]=make_boxed(map); p->htop+=4;
            if(cases[operation].arity==1) p->reg[0]=p->reg[1];
            Eterm *heap=p->htop; size_t live=domain->current,limit=domain->limit;
            BeamSystemAllocator system=domain->system;
            if(!mode) domain->limit=live; else domain->system.allocate=deny;
            BeamProcessStatus status=run(p); domain->limit=limit; domain->system=system;
            CHECK(p->htop==heap && domain->current==live);
            CHECK(status==BEAM_PROCESS_DONE && beam_alloc_domain_failure(domain)==BEAM_ALLOC_OK);
            CHECK(beam_process_result(p)==cases[operation].expected);
            beam_alloc_domain_begin_operation(domain); beam_process_destroy(p); CHECK(domain->current==baseline);
        }
    }
}
static void work_boundaries(BeamWorld *world,BeamCodeModule *module)
{
    BeamAllocDomain *domain=world->space->domain; size_t baseline=domain->current;
    const char *names[]={"flat","large","guard_large","size_empty","size_flat","size_large","guard_size_large"};
    const Eterm sizes[]={make_small(0),make_small(2),make_small(33),atom(world,"yes")};
    for(size_t n=0;n<sizeof(names)/sizeof(*names);++n) for(unsigned hit=0;hit<2;++hit) {
        Eterm expected=n>=3?sizes[n-3]:n==2?atom(world,hit?"yes":"no"):hit?am_true:am_false;
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            Eterm key=make_small(hit?1:99); BeamProcess *p=create(world,module,names[n],&key,1);
            BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000;
            budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget);
            BeamProcessStatus status=run(p);
            if(!pass) { CHECK(status==BEAM_PROCESS_DONE); required=credit-budget->remaining; CHECK(required>1 && required<10000); }
            else if(credit==required) CHECK(status==BEAM_PROCESS_DONE && budget->remaining==0);
            else CHECK(status==BEAM_PROCESS_WORK_LIMIT);
            if(status==BEAM_PROCESS_DONE) CHECK(beam_process_result(p)==expected);
            beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(domain->current==baseline);
        }
    }
}
int main(int argc,char **argv)
{
    FILE *file; long length; CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)length);
    CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    BeamEngine *engine; BeamWorld *world; BeamCodeModule *module; BeamBeamError error;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&world)==BEAM_WORLD_OK); beam_engine_enter(engine);
    BeamCodeStatus loaded=beam_code_load(world->space,bytes,(size_t)length,&module,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"load=%d stage=%s offset=%zu\n",loaded,error.stage,error.offset);
    CHECK(loaded==BEAM_CODE_OK); free(bytes); vectors(world,module); allocation_free_lookup(world,module); work_boundaries(world,module);
    beam_engine_leave(engine); BeamReclamation *reclamation;
    CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK && beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK); beam_reclamation_release(reclamation); beam_world_release(world);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_MAP_KEY_OK flatmap=true hamt=true missing=true badmap=true guards=true profile_refusal=true allocation_free_lookup=true cardinality=true work_prefixes=true balanced=true");
    return 0;
}
