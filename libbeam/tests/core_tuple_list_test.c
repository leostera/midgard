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
#ifndef BEAM_TEST_LIST_INPUT
#define BEAM_TEST_LIST_INPUT 0
#endif
static const int list_input=BEAM_TEST_LIST_INPUT;
static Eterm convert(BeamProcess *p)
{ return list_input?beam_bif_list_to_tuple_1(p,p->reg,NULL):beam_bif_tuple_to_list_1(p,p->reg,NULL); }
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,size_t count,size_t bytes,int gc)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p; unsigned char input[100]; memset(input,0x71,sizeof(input));
    CHECK(count<=129 && bytes<=sizeof(input) && beam_atoms_find(w->space->atoms,"convert",7,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,m->name,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create_binary(entry,input,bytes,1024,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    if(count) {
        Eterm value=p->reg[0],*hp=p->htop; hp[0]=make_arityval(count);
        for(size_t i=1;i<=count;++i) hp[i]=i%2?make_small(-(Sint)i):value;
        p->reg[0]=make_tuple(hp); p->htop+=count+1;
    } else p->reg[0]=make_tuple(w->space->engine->empty_tuple)|TAG_LITERAL_PTR;
    Eterm expected=p->reg[0];
    if(list_input) {
        Eterm result=NIL,*t=tuple_val(expected);
        for(size_t i=count;i>0;--i) { result=CONS(p->htop,t[i],result); p->htop+=2; }
        p->reg[0]=result;
    }
    p->construction_root=TUPLE2(p->htop,p->reg[0],expected); p->htop+=3;
    for(unsigned i=0;i<100 && p->i[0]!=op_call_bif_W;++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
    CHECK(p->i[0]==op_call_bif_W); p->heap_reserved=13;
    if(gc) while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL;
    return p;
}
static void source(BeamProcess *p,size_t count,size_t bytes)
{
    Eterm *roots=tuple_val(p->construction_root),*t=tuple_val(roots[2]); CHECK(arityval(t[0])==count);
    if(list_input) {
        Eterm tail=roots[1];
        for(size_t i=1;i<=count;++i) { CHECK(is_list(tail) && CAR(list_val(tail))==t[i]); tail=CDR(list_val(tail)); }
        CHECK(is_nil(tail));
    } else CHECK(roots[1]==roots[2]);
    for(size_t i=1;i<=count;++i) {
        if(i%2) CHECK(t[i]==make_small(-(Sint)i));
        else { BeamBitstringView view; CHECK(beam_bitstring_view(t[i],&view) && view.bit_size==8*bytes && view.data[0]==0x71 && view.data[bytes-1]==0x71); CHECK(t[i]==t[2]); }
    }
}
static void check_result(BeamProcess *p,Eterm result,size_t count,size_t bytes)
{
    source(p,count,bytes); Eterm *t=tuple_val(tuple_val(p->construction_root)[2]);
    if(list_input) {
        CHECK(is_tuple(result) && arityval(*tuple_val(result))==count);
        CHECK(count?!is_literal_ptr(result):is_literal_ptr(result));
        for(size_t i=1;i<=count;++i) CHECK(tuple_val(result)[i]==t[i]);
    } else {
        for(size_t i=1;i<=count;++i) { CHECK(is_list(result) && !is_literal_ptr(result)); Eterm *cell=list_val(result); CHECK(CAR(cell)==t[i]); result=CDR(cell); }
        CHECK(is_nil(result));
    }
}
static BeamProcessStatus run(BeamProcess *p)
{ BeamProcessStatus s=BEAM_PROCESS_YIELDED; for(unsigned i=0;i<100 && s==BEAM_PROCESS_YIELDED;++i) s=beam_process_run(p,1,100); return s; }
static void semantics(BeamWorld *w,BeamCodeModule *m)
{
    const size_t counts[]={0,1,4,64,129};
    for(size_t i=0;i<5;++i) for(size_t bytes=16;bytes<=100;bytes+=84) for(int gc=0;gc<2;++gc) {
        BeamProcess *p=create(w,m,counts[i],bytes,gc);
        if(gc) while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
        CHECK(run(p)==BEAM_PROCESS_DONE); check_result(p,beam_process_result(p),counts[i],bytes);
        if(gc && counts[i]) CHECK(p->collections);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); check_result(p,beam_process_result(p),counts[i],bytes); beam_process_destroy(p);
    }
    for(unsigned kind=0;kind<6;++kind) {
        BeamProcess *p=create(w,m,2,100,0);
        if(kind==0) p->reg[0]=list_input?tuple_val(p->construction_root)[2]:NIL;
        if(kind==1) p->reg[0]=am_ok;
        if(kind==2) p->reg[0]=make_small(42);
        if(kind==3) p->reg[0]=tuple_val(tuple_val(p->construction_root)[2])[2];
        if(kind==4) { p->reg[0]=CONS(p->htop,am_ok,list_input?am_true:NIL); p->htop+=2; }
        if(kind==5) { double v=1.0; p->htop[0]=_make_header(1,FLOAT_SUBTAG); memcpy(p->htop+1,&v,sizeof(v)); p->reg[0]=make_boxed(p->htop); p->htop+=2; }
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); source(p,2,100); beam_process_destroy(p);
    }
}
static void *deny(void *ctx,size_t bytes) { (void)ctx; (void)bytes; return NULL; }
static void prefixes(BeamWorld *w,BeamCodeModule *m,size_t count)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count;
    for(unsigned mode=0;mode<3;++mode) {
        BeamProcess *p=create(w,m,count,100,1); BeamSystemAllocator system=d->system; size_t limit=d->limit; Eterm *top=p->htop;
        if(mode==0) d->limit=d->current; if(mode==1) d->system.allocate=deny;
        Eterm result=convert(p);
        if(count && mode<2) CHECK(is_non_value(result) && p->status==(mode?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT) && p->htop==top);
        else { check_result(p,result,count,100); CHECK(count?p->collections>0:p->htop==top && !p->collections); }
        CHECK(p->heap_reserved==13); source(p,count,100);
        d->system=system; d->limit=limit; beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline && d->block_count==blocks);
    }
    for(int gc=0;gc<2;++gc) {
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            BeamProcess *p=create(w,m,count,16,gc); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000; budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
            Eterm result=convert(p);
            if(!pass) { check_result(p,result,count,16); required=credit-budget->remaining; CHECK(required>=1 && required<100000); }
            else if(credit<required) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT);
            else { check_result(p,result,count,16); CHECK(!budget->remaining); }
            CHECK(p->heap_reserved==13); source(p,count,16);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && d->block_count==blocks);
        }
    }
}
static void bad_tail_prefixes(BeamWorld *w,BeamCodeModule *m)
{
    if(!list_input) return;
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current;
    for(uint64_t credit=0;credit<=66;++credit) {
        BeamProcess *p=create(w,m,65,16,0); Eterm tail=p->reg[0];
        for(unsigned i=1;i<65;++i) tail=CDR(list_val(tail));
        CDR(list_val(tail))=am_ok; Eterm *top=p->htop;
        BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); budget->remaining=budget->limit=credit;
        beam_work_domain_borrow(d,budget); CHECK(is_non_value(convert(p)) && !budget->remaining);
        if(credit<66) CHECK(p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL);
        else CHECK(p->freason==BEAM_EXC_BADARG && !budget->exhausted);
        Eterm *roots=tuple_val(p->construction_root),*expected=tuple_val(roots[2]); tail=roots[1];
        for(size_t i=1;i<=65;++i) { CHECK(is_list(tail) && CAR(list_val(tail))==expected[i]); tail=CDR(list_val(tail)); }
        CHECK(tail==am_ok && p->htop==top && !p->collections);
        beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline);
    }
}
int main(int argc,char **argv)
{
    CHECK(argc==2); FILE *f=fopen(argv[1],"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK);
    beam_engine_enter(engine); BeamCodeModule *m; BeamBeamError error; BeamCodeStatus loaded=beam_code_load(w->space,bytes,(size_t)size,&m,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"tuple/list load=%d stage=%s\n",loaded,error.stage?error.stage:"unknown"); CHECK(loaded==BEAM_CODE_OK); free(bytes);
    size_t baseline=w->space->domain->current; semantics(w,m); prefixes(w,m,0); prefixes(w,m,65); bad_tail_prefixes(w,m); CHECK(w->space->domain->current==baseline); beam_engine_leave(engine);
    BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    printf("CORE_TUPLE_LIST_DIRECTION list_input=%d\n",list_input);
    puts("CORE_TUPLE_LIST_OK actual_bif=true empty=true order=true shared_elements=true source_immutable=true moving_gc=true badarg=true heap_credit=true allocation_work_prefixes=true balanced=true"); return 0;
}
