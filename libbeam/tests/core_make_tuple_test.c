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
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,Sint count,size_t bytes,int gc)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p; unsigned char input[100]; memset(input,0x7f,sizeof(input));
    CHECK(bytes<=sizeof(input) && beam_atoms_find(w->space->atoms,"build",5,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,m->name,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create_binary(entry,input,bytes,1024,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    p->reg[0]=TUPLE2(p->htop,make_small(count),p->reg[0]); p->htop+=3;
    for(unsigned i=0;i<100 && p->i[0]!=op_call_bif_W;++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
    CHECK(p->i[0]==op_call_bif_W); p->heap_reserved=13;
    if(gc) while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL;
    return p;
}
static void binary(Eterm value,size_t bytes)
{ BeamBitstringView view; CHECK(beam_bitstring_view(value,&view) && view.bit_size==8*bytes && view.data[0]==0x7f && view.data[bytes-1]==0x7f); }
static void tuple(Eterm value,size_t count,size_t bytes)
{
    CHECK(is_tuple(value) && arityval(*tuple_val(value))==count);
    if(!count) { CHECK(is_literal_ptr(value) && tuple_val(value)[1]==THE_NON_VALUE); return; }
    CHECK(!is_literal_ptr(value)); Eterm *t=tuple_val(value); binary(t[1],bytes);
    for(size_t i=1;i<=count;++i) CHECK(t[i]==t[1]);
}
static BeamProcessStatus run(BeamProcess *p)
{ BeamProcessStatus s=BEAM_PROCESS_YIELDED; for(unsigned i=0;i<100 && s==BEAM_PROCESS_YIELDED;++i) s=beam_process_run(p,1,100); return s; }
static void semantics(BeamWorld *w,BeamCodeModule *m)
{
    const size_t counts[]={0,1,4,64,129};
    for(size_t n=0;n<5;++n) for(size_t bytes=16;bytes<=100;bytes+=84) for(int gc=0;gc<2;++gc) {
        BeamProcess *p=create(w,m,(Sint)counts[n],bytes,gc);
        if(gc) while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
        CHECK(run(p)==BEAM_PROCESS_DONE); tuple(beam_process_result(p),counts[n],bytes);
        if(gc && counts[n]) CHECK(p->collections);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); tuple(beam_process_result(p),counts[n],bytes); beam_process_destroy(p);
    }
    for(unsigned kind=0;kind<6;++kind) {
        BeamProcess *p=create(w,m,1,16,0); Eterm *hp=p->htop;
        if(kind==0) p->reg[0]=make_small(-1);
        if(kind==1) p->reg[0]=make_small((Sint)MAX_ARITYVAL+1);
        if(kind==2) p->reg[0]=NIL;
        if(kind==3) p->reg[0]=am_false;
        if(kind==4) { hp[0]=_make_header(1,POS_BIG_SUBTAG); hp[1]=(Uint)1<<60; p->reg[0]=make_boxed(hp); p->htop+=2; }
        if(kind==5) { double v=1.0; hp[0]=_make_header(1,FLOAT_SUBTAG); memcpy(hp+1,&v,sizeof(v)); p->reg[0]=make_boxed(hp); p->htop+=2; }
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
    }
    BeamProcess *p=create(w,m,MAX_ARITYVAL,16,0);
    CHECK(is_non_value(beam_bif_make_tuple_2(p,p->reg,NULL)) && p->status==BEAM_PROCESS_LIMIT && p->freason==BEAM_EXC_NULL); beam_process_destroy(p);
}
static void *deny(void *ctx,size_t bytes) { (void)ctx; (void)bytes; return NULL; }
static void prefixes(BeamWorld *w,BeamCodeModule *m,size_t count)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count;
    for(unsigned mode=0;mode<3;++mode) {
        BeamProcess *p=create(w,m,(Sint)count,100,1); BeamSystemAllocator system=d->system; size_t limit=d->limit;
        Eterm *top=p->htop;
        if(mode==0) d->limit=d->current; if(mode==1) d->system.allocate=deny;
        Eterm result=beam_bif_make_tuple_2(p,p->reg,NULL);
        if(count && mode<2) CHECK(is_non_value(result) && p->status==(mode?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT) && p->htop==top);
        else { tuple(result,count,100); CHECK(count?p->collections>0:p->htop==top && !p->collections); }
        CHECK(p->heap_reserved==13); binary(p->reg[1],100);
        d->system=system; d->limit=limit; beam_alloc_domain_begin_operation(d); beam_process_destroy(p);
        CHECK(d->current==baseline && d->block_count==blocks);
    }
    for(int gc=0;gc<2;++gc) {
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            BeamProcess *p=create(w,m,(Sint)count,16,gc); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000; budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
            Eterm result=beam_bif_make_tuple_2(p,p->reg,NULL);
            if(!pass) { tuple(result,count,16); required=credit-budget->remaining; CHECK(required>=1 && required<100000); }
            else if(credit<required) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT);
            else { tuple(result,count,16); CHECK(!budget->remaining); }
            CHECK(p->heap_reserved==13); binary(p->reg[1],16);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && d->block_count==blocks);
        }
    }
}
static void close_world(BeamWorld *w)
{ BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w); }
int main(int argc,char **argv)
{
    CHECK(argc==2); FILE *f=fopen(argv[1],"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w,*peer; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK && beam_world_create(engine,&peer)==BEAM_WORLD_OK);
    beam_engine_enter(engine); BeamCodeModule *m,*pm; BeamBeamError error;
    CHECK(beam_code_load(w->space,bytes,(size_t)size,&m,&error)==BEAM_CODE_OK && beam_code_load(peer->space,bytes,(size_t)size,&pm,&error)==BEAM_CODE_OK); free(bytes);
    size_t baseline=w->space->domain->current; semantics(w,m); prefixes(w,m,0); prefixes(w,m,65); CHECK(w->space->domain->current==baseline);
    BeamProcess *survivor=create(peer,pm,0,16,1); survivor->construction_root=beam_bif_make_tuple_2(survivor,survivor->reg,NULL);
    CHECK(survivor->construction_root==(make_tuple(engine->empty_tuple)|TAG_LITERAL_PTR));
    beam_engine_leave(engine); close_world(w); beam_engine_enter(engine);
    CHECK(beam_process_collect(survivor,0)==BEAM_PROCESS_YIELDED); tuple(survivor->construction_root,0,16); beam_process_destroy(survivor);
    beam_engine_leave(engine); close_world(peer);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_MAKE_TUPLE_OK actual_bif=true empty_singleton=true alias_fill=true heap_ref_binaries=true moving_gc=true badarg=true native_arity_bound=true heap_credit=true allocation_work_prefixes=true balanced=true"); return 0;
}
