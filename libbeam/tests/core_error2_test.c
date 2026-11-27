/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "stacktrace.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static void binary(Eterm value)
{ BeamBitstringView v; CHECK(beam_bitstring_view(value,&v) && v.bit_size==800 && v.data[0]==0x6d && v.data[99]==0x6d); }
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,unsigned kind,int gc)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p; unsigned char bytes[100]; memset(bytes,0x6d,sizeof(bytes));
    CHECK(beam_atoms_find(w->space->atoms,"crash",5,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,m->name,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create_binary(entry,bytes,sizeof(bytes),1024,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    Eterm reason=p->reg[0],args=NIL;
    if(kind==1 || kind==2) { args=CONS(p->htop,reason,kind==1?NIL:am_ok); p->htop+=2; }
    if(kind==3) args=am_ok;
    if(kind==4) args=make_small(42);
    if(kind==5) { args=TUPLE1(p->htop,reason); p->htop+=2; }
    p->reg[0]=TUPLE2(p->htop,reason,args); p->htop+=3;
    for(unsigned i=0;i<100 && p->i[0]!=op_call_bif_W;++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
    CHECK(p->i[0]==op_call_bif_W); p->heap_reserved=13;
    if(gc) while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL;
    return p;
}
static void wrapper(BeamProcess *p,size_t credit)
{
    CHECK(p->freason==BEAM_EXC_ERROR_2 && is_tuple(p->fvalue) && arityval(*tuple_val(p->fvalue))==2 && p->heap_reserved==credit);
    binary(tuple_val(p->fvalue)[1]); CHECK(tuple_val(p->fvalue)[1]==p->reg[0] && tuple_val(p->fvalue)[2]==p->reg[1]);
}
static BeamProcessStatus run(BeamProcess *p)
{ BeamProcessStatus s=BEAM_PROCESS_YIELDED; for(unsigned i=0;i<100 && s==BEAM_PROCESS_YIELDED;++i) s=beam_process_run(p,1,100); return s; }
static void semantics(BeamWorld *w,BeamCodeModule *m)
{
    for(unsigned kind=0;kind<6;++kind) for(int gc=0;gc<2;++gc) {
        BeamProcess *p=create(w,m,kind,gc);
        /* A compiled call invalidates caller heap credit. Force its GC after
         * accounting for that boundary; primitive tests below preserve credit. */
        if(gc) while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION); wrapper(p,0); binary(p->exception_value); CHECK(!gc || p->collections);
        Eterm down; CHECK(beam_error_down_reason(p,&down)==BEAM_PROCESS_READY);
        Eterm *reason=tuple_val(down); binary(reason[1]); CHECK(is_list(reason[2]));
        Eterm *frame=tuple_val(CAR(list_val(reason[2])));
        CHECK(arityval(frame[0])==4 && frame[1]==m->name);
        Eterm crash; CHECK(beam_atoms_find(w->space->atoms,"crash",5,&crash)==BEAM_ATOM_OK && frame[2]==crash);
        CHECK(frame[3]==(kind<=2?tuple_val(p->fvalue)[2]:make_small(1)));
        p->construction_root=down; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_EXCEPTION);
        binary(tuple_val(p->construction_root)[1]); binary(p->exception_value); beam_process_destroy(p);
    }
}
static void *deny(void *ctx,size_t n) { (void)ctx; (void)n; return NULL; }
static void prefixes(BeamWorld *w,BeamCodeModule *m)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count;
    for(unsigned mode=0;mode<3;++mode) {
        BeamProcess *p=create(w,m,1,1); size_t limit=d->limit; BeamSystemAllocator system=d->system;
        if(mode==0) d->limit=d->current; if(mode==1) d->system.allocate=deny;
        CHECK(is_non_value(beam_bif_error_2(p,p->reg,NULL)));
        if(mode<2) {
            CHECK(p->status==(mode?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT) && p->freason==BEAM_EXC_NULL && p->fvalue==NIL);
            binary(p->reg[0]); binary(CAR(list_val(p->reg[1])));
        } else { wrapper(p,13); CHECK(p->collections); }
        d->system=system; d->limit=limit; beam_alloc_domain_begin_operation(d); beam_process_destroy(p);
        CHECK(d->current==baseline && d->block_count==blocks);
    }
    for(int gc=0;gc<2;++gc) {
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            BeamProcess *p=create(w,m,2,gc); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000; budget->remaining=budget->limit=credit; beam_work_domain_borrow(d,budget);
            CHECK(is_non_value(beam_bif_error_2(p,p->reg,NULL)));
            if(!pass) { wrapper(p,13); required=credit-budget->remaining; CHECK(required>1 && required<100000); }
            else if(credit<required) CHECK(p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL && p->fvalue==NIL);
            else { wrapper(p,13); CHECK(!budget->remaining); }
            binary(p->reg[0]); binary(CAR(list_val(p->reg[1])));
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && d->block_count==blocks);
        }
    }
}
int main(int argc,char **argv)
{
    CHECK(argc==2); FILE *f=fopen(argv[1],"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK);
    beam_engine_enter(engine); BeamCodeModule *m; BeamBeamError error; CHECK(beam_code_load(w->space,bytes,(size_t)size,&m,&error)==BEAM_CODE_OK); free(bytes);
    size_t baseline=w->space->domain->current; semantics(w,m); prefixes(w,m); CHECK(w->space->domain->current==baseline); beam_engine_leave(engine);
    BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_ERROR2_OK actual_error=true wrapper=true arbitrary_args=true terminal_reason=true down_trace=true moving_gc=true heap_credit=true allocation_work_prefixes=true balanced=true unwind=false"); return 0;
}
