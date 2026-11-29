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
static Eterm atom(BeamWorld *w,const char *name)
{ Eterm value; CHECK(beam_atoms_find(w->space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value; }
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,const char *name)
{
    BeamCodeEntry *entry; BeamProcess *p; Eterm arg=NIL;
    CHECK(beam_code_entry_acquire(w->space,m->name,atom(w,name),1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&arg,1,2048,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); return p;
}
static Eterm selectors(BeamProcess *p,size_t count,Eterm tail)
{ while(count--) { tail=CONS(p->htop,am_error_handler,tail); p->htop+=2; } return tail; }
static BeamProcess *query(BeamWorld *w,BeamCodeModule *m,int count)
{
    BeamProcess *p=create(w,m,"query"); p->reg[0]=count<0?am_error_handler:selectors(p,(size_t)count,NIL); return p;
}
static int at_bif(BeamProcess *p)
{
    if(p->i[0]!=op_call_bif_W) return 0;
    BeamBifFn fn; memcpy(&fn,&p->i[1],sizeof(fn)); return fn==beam_bif_process_info_2;
}
static void enter(BeamProcess *p)
{ for(unsigned i=0;i<100 && !at_bif(p);++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED); CHECK(at_bif(p)); }
static void fill(BeamProcess *p) { while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL; }
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus s=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (s==BEAM_PROCESS_READY || s==BEAM_PROCESS_YIELDED);++i) s=beam_process_run(p,1,100);
    return s;
}
static void tuple(Eterm value,Eterm handler)
{ CHECK(is_tuple(value) && arityval(*tuple_val(value))==2 && tuple_val(value)[1]==am_error_handler && tuple_val(value)[2]==handler); }
static void result(Eterm value,int count,Eterm handler)
{
    if(count<0) { tuple(value,handler); return; }
    while(count--) { CHECK(is_list(value)); tuple(list_val(value)[0],handler); value=list_val(value)[1]; }
    CHECK(value==NIL);
}
typedef struct { BeamSystemAllocator backing; size_t left; } Prefix;
static void *allocate(void *context,size_t size)
{ Prefix *p=context; if(!p->left) return NULL; --p->left; return p->backing.allocate(p->backing.context,size); }
static void release(void *context,void *ptr)
{ Prefix *p=context; p->backing.release(p->backing.context,ptr); }
static void boundaries(BeamWorld *w,BeamCodeModule *m,int count)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current;
    for(unsigned gc=0;gc<2;++gc) {
        BeamProcess *p=query(w,m,count); enter(p); if(gc) fill(p);
        CHECK(run(p)==BEAM_PROCESS_DONE); result(beam_process_result(p),count,am_error_handler);
        if(gc && count) CHECK(p->collections>0);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); result(beam_process_result(p),count,am_error_handler); beam_process_destroy(p);
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            p=query(w,m,count); enter(p); if(gc) fill(p);
            BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); uint64_t credit=pass?pass-1:1000000;
            budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget); BeamProcessStatus s=run(p);
            if(!pass) { CHECK(s==BEAM_PROCESS_DONE); required=credit-budget->remaining; CHECK(required>1 && required<20000); }
            else if(credit<required) CHECK(s==BEAM_PROCESS_WORK_LIMIT);
            else CHECK(s==BEAM_PROCESS_DONE && !budget->remaining);
            if(s==BEAM_PROCESS_DONE) result(beam_process_result(p),count,am_error_handler);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline);
        }
    }
    for(unsigned direct=0;direct<2;++direct) {
        int done=0;
        for(size_t prefix=0;prefix<20 && !done;++prefix) {
            BeamProcess *p=query(w,m,count); enter(p); if(direct) p->heap_reserved=11; fill(p);
            size_t credit=p->heap_reserved,limit=d->limit,live=d->current; Eterm *heap=p->htop;
            Prefix state={d->system,prefix?prefix-1:0};
            if(!prefix) d->limit=live; else d->system=(BeamSystemAllocator){&state,allocate,release};
            Eterm output;
            if(direct) output=beam_bif_process_info_2(p,p->reg,NULL);
            else { (void)run(p); output=beam_process_result(p); }
            d->limit=limit; d->system=state.backing;
            CHECK(p->heap_reserved==credit);
            if(is_non_value(output)) {
                CHECK(count && p->status==(prefix?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT));
                CHECK(p->htop==heap && !p->collections && d->current==live);
            } else { result(output,count,am_error_handler); done=count?1:prefix==1; }
            beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline);
        }
        CHECK(done);
    }
}
static void semantics(BeamWorld *w,BeamCodeModule *m,BeamProcess *target,Eterm pid)
{
    /* Private state setup proves the query reads its target. This is not
     * admission of process_flag or custom error-handler execution. */
    target->error_handler=am_true;
    for(int count=-1;count<=2;++count) {
        BeamProcess *p=create(w,m,"other"); Eterm selector=count<0?am_error_handler:selectors(p,(size_t)count,NIL);
        p->reg[0]=TUPLE2(p->htop,pid,selector); p->htop+=3;
        CHECK(run(p)==BEAM_PROCESS_DONE); result(beam_process_result(p),count,am_true); beam_process_destroy(p);
    }
    for(unsigned kind=0;kind<4;++kind) {
        BeamProcess *p=create(w,m,"query");
        p->reg[0]=kind==0?make_small(1):kind==1?selectors(p,1,am_true):kind==2?am_true:CONS(p->htop,make_small(1),NIL);
        if(kind==3) p->htop+=2;
        CHECK(run(p)==(kind==2?BEAM_PROCESS_REFUSED:BEAM_PROCESS_EXCEPTION));
        if(kind!=2) CHECK(p->exception_value==am_badarg); beam_process_destroy(p);
    }
    BeamProcess *p=create(w,m,"other"); p->reg[0]=TUPLE2(p->htop,am_true,am_error_handler); p->htop+=3;
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
    beam_process_destroy(target);
    for(int count=-1;count<=1;++count) {
        p=create(w,m,"other"); Eterm selector=count<0?am_error_handler:selectors(p,(size_t)count,NIL);
        p->reg[0]=TUPLE2(p->htop,pid,selector); p->htop+=3; CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==am_undefined); beam_process_destroy(p);
    }
    p=create(w,m,"other"); Eterm improper=selectors(p,1,am_true);
    p->reg[0]=TUPLE2(p->htop,pid,improper); p->htop+=3;
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
}
int main(int argc,char **argv)
{
    FILE *f; CHECK(argc==2 && (f=fopen(argv[1],"rb")) && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w; BeamCodeModule *m; BeamBeamError error;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK); beam_engine_enter(engine);
    CHECK(beam_code_load(w->space,bytes,(size_t)size,&m,&error)==BEAM_CODE_OK); free(bytes);
    BeamProcess *target=create(w,m,"identity"); Eterm pid; CHECK(beam_process_identity(target,&pid)==BEAM_PROCESS_READY && target->error_handler==am_error_handler);
    boundaries(w,m,-1); boundaries(w,m,0); boundaries(w,m,2); boundaries(w,m,128); semantics(w,m,target,pid);
    beam_engine_leave(engine); BeamReclamation *r;
    CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK);
    beam_reclamation_release(r); beam_world_release(w); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_PROCESS_INFO_OK actual_error_handler=true self_other_dead=true selector_lists=true badarg_refusal=true moving_gc=true heap_credit=true allocation_work_prefixes=true balanced=true"); return 0;
}
