/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "apply.h"
#include "fun.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct { size_t live,bytes; } Memory;
typedef union { max_align_t alignment; size_t size; } MemoryHeader;
static void *owned_allocate(void *context,size_t size)
{
    Memory *m=context; if(size>SIZE_MAX-sizeof(MemoryHeader)) return NULL;
    MemoryHeader *h=malloc(sizeof(*h)+size); if(!h) return NULL;
    h->size=size; ++m->live; m->bytes+=size; return h+1;
}
static void owned_release(void *context,void *pointer)
{
    Memory *m=context; MemoryHeader *h=(MemoryHeader *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size;
    memset(pointer,0xa5,h->size); free(h);
}
static Eterm atom(BeamWorld *w,const char *name)
{
    Eterm value; if(beam_atoms_find(w->space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK) return value;
    CHECK(beam_atoms_intern(w->space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value;
}
static BeamCodeModule *load(BeamWorld *w,const char *path)
{
    FILE *f=fopen(path,"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamCodeModule *module; BeamBeamError error; BeamCodeStatus status=beam_code_load(w->space,bytes,(size_t)size,&module,&error);
    if(status!=BEAM_CODE_OK) fprintf(stderr,"load=%d stage=%s offset=%zu\n",status,error.stage,error.offset);
    CHECK(status==BEAM_CODE_OK); free(bytes); return module;
}
static BeamProcess *create_at(BeamWorld *w,BeamCodeModule *host,const char *function)
{
    BeamCodeEntry *entry; BeamProcess *p; Eterm input=NIL;
    CHECK(beam_code_entry_acquire(w->space,host->name,atom(w,function),1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&input,1,4096,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); return p;
}
static BeamProcess *create(BeamWorld *w,BeamCodeModule *host) { return create_at(w,host,"identity"); }
static Eterm list(BeamProcess *p,const Eterm *values,size_t count,Eterm tail)
{
    CHECK((size_t)(p->stop-p->htop)>2*count+S_RESERVED);
    while(count) { tail=CONS(p->htop,values[--count],tail); p->htop+=2; } return tail;
}
static void setup(BeamProcess *p,Eterm module,Eterm function,const Eterm *values,size_t count)
{ p->reg[0]=module; p->reg[1]=function; p->reg[2]=list(p,values,count,NIL); }
static void fill(BeamProcess *p)
{ while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL; }
static void semantics(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target)
{
    Eterm one=atom(w,"one"),pair=atom(w,"pair"),zero=atom(w,"zero"),values[]={make_small(41),make_small(42)};
    for(unsigned nested=0;nested<4;++nested) {
        BeamProcess *p=create(w,host); setup(p,target->name,pair,values,2);
        for(unsigned i=0;i<nested;++i) { Eterm triple[]={p->reg[0],p->reg[1],p->reg[2]}; setup(p,am_erlang,am_apply,triple,3); }
        const Export *entry=beam_apply(p); CHECK(entry && entry->owner==target && p->reg[0]==values[0] && p->reg[1]==values[1]);
        CHECK(target->users==1 && p->fun_leases); p->i=entry->dispatch.addresses[0];
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && target->users==1);
        CHECK(beam_process_run(p,100,1000)==BEAM_PROCESS_DONE);
        Eterm result=beam_process_result(p); CHECK(is_tuple(result) && tuple_val(result)[1]==values[0] && tuple_val(result)[2]==values[1]);
        beam_process_destroy(p); CHECK(!target->users);
    }
    BeamProcess *p=create(w,host); setup(p,target->name,zero,NULL,0);
    CHECK(beam_apply(p)); beam_process_destroy(p);
    p=create(w,host); p->reg[0]=values[0]; p->reg[1]=target->name; p->reg[2]=one;
    CHECK(beam_fixed_apply(p,1) && p->reg[0]==values[0]); beam_process_destroy(p);
    p=create(w,host); setup(p,target->name,one,values,1); p->reg[3]=am_erlang; p->reg[4]=am_apply;
    CHECK(beam_fixed_apply(p,3) && p->reg[0]==values[0]); beam_process_destroy(p);
    /* Malformed arguments and native MAX_ARG precedence; no argument registers
     * are partially overwritten during list parsing. */
    for(unsigned kind=0;kind<6;++kind) {
        p=create(w,host); setup(p,target->name,one,values,1);
        if(kind==0) p->reg[0]=NIL;
        if(kind==1) p->reg[1]=make_small(0);
        if(kind==2) p->reg[2]=make_small(0);
        if(kind==3) p->reg[2]=list(p,values,1,am_true);
        if(kind>=4) { Eterm many[256]; for(size_t i=0;i<256;++i) many[i]=make_small(i); p->reg[2]=list(p,many,kind==4?255:256,am_true); }
        Eterm before[]={p->reg[0],p->reg[1],p->reg[2]};
        CHECK(!beam_apply(p) && p->freason==(kind==5?BEAM_EXC_SYSTEM_LIMIT:BEAM_EXC_BADARG));
        CHECK(!memcmp(before,p->reg,sizeof(before)) && !p->fun_leases); beam_process_destroy(p);
    }
    p=create(w,host); Eterm bad[]={NIL,one,NIL}; setup(p,am_erlang,am_apply,bad,3);
    CHECK(!beam_apply(p) && p->freason==BEAM_EXC_BADARG && p->reg[0]==NIL && p->reg[1]==one && p->reg[2]==NIL); beam_process_destroy(p);
    p=create(w,host); Eterm many[255]; for(size_t i=0;i<255;++i) many[i]=NIL;
    setup(p,target->name,one,many,255); CHECK(!beam_apply(p) && p->status==BEAM_PROCESS_REFUSED); beam_process_destroy(p);
    p=create(w,host); setup(p,am_erlang,am_abs,values,1);
    const Export *native=beam_apply(p); CHECK(native && !native->owner && !p->fun_leases); beam_process_destroy(p);
}
static void fixed_error(BeamWorld *w,BeamCodeModule *host)
{
    BeamProcess *p=create(w,host); Eterm *hp=p->htop;
    p->reg[0]=TUPLE1(hp,make_small(17)); p->htop+=2;
    hp=p->htop; p->reg[1]=TUPLE1(hp,make_small(18)); p->htop+=2;
    p->reg[2]=NIL; p->heap_reserved=11; fill(p);
    CHECK(!beam_fixed_apply(p,1) && p->freason==BEAM_EXC_BADARG && p->collections==1 && p->heap_reserved==11);
    CHECK(is_tuple(p->reg[0]) && tuple_val(p->reg[0])[1]==make_small(18) && p->reg[1]==NIL);
    CHECK(is_list(p->reg[2]) && is_tuple(list_val(p->reg[2])[0]) && tuple_val(list_val(p->reg[2])[0])[1]==make_small(17));
    CHECK(list_val(p->reg[2])[1]==NIL); beam_process_destroy(p);
}
static void lifetime(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target)
{
    BeamProcess *p=create(w,host); Eterm value=make_small(1); const BeamInstr *initial=p->i; Eterm cp=*p->stop;
    setup(p,target->name,atom(w,"one"),&value,1); const Export *entry=beam_apply(p); CHECK(entry);
    p->i=entry->dispatch.addresses[0]; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && target->users==1);
    p->i=initial; *p->stop=(Eterm)entry->dispatch.addresses[0];
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && target->users==1);
    *p->stop=cp; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && !target->users && !p->fun_leases);
    beam_process_destroy(p);
}
typedef struct { BeamSystemAllocator backing; size_t left; } Prefix;
static void *allocate(void *context,size_t size)
{ Prefix *p=context; if(!p->left) return NULL; --p->left; return p->backing.allocate(p->backing.context,size); }
static void release(void *context,void *ptr)
{ Prefix *p=context; p->backing.release(p->backing.context,ptr); }
static void boundaries(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target)
{
    BeamAllocDomain *d=w->space->domain; Eterm function=atom(w,"one"),value=make_small(1); size_t baseline=d->current;
    for(unsigned fixed=0;fixed<2;++fixed) {
        int done=0;
        for(size_t prefix=0;prefix<20 && !done;++prefix) {
            BeamProcess *p=create(w,host);
            if(fixed) { p->reg[0]=value; p->reg[1]=NIL; p->reg[2]=function; fill(p); }
            else setup(p,target->name,function,&value,1);
            Eterm before[]={p->reg[0],p->reg[1],p->reg[2]}; Eterm *heap=p->htop;
            size_t limit=d->limit,live=d->current; Prefix state={d->system,prefix?prefix-1:0};
            if(!prefix) d->limit=live; else d->system=(BeamSystemAllocator){&state,allocate,release};
            const Export *result=fixed?beam_fixed_apply(p,1):beam_apply(p);
            d->limit=limit; d->system=state.backing;
            if(p->status!=BEAM_PROCESS_READY) {
                CHECK(!result && p->status==(prefix?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT));
                CHECK(!memcmp(before,p->reg,sizeof(before)) && p->htop==heap && !p->collections && !p->fun_leases && d->current==live);
            } else { CHECK(prefix>1 && (fixed?p->freason==BEAM_EXC_BADARG:result!=NULL)); done=1; }
            beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline && !target->users);
        }
        CHECK(done);
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            BeamProcess *p=create(w,host);
            if(fixed) { p->reg[0]=value; p->reg[1]=NIL; p->reg[2]=function; fill(p); }
            else { setup(p,target->name,function,&value,1); Eterm triple[]={p->reg[0],p->reg[1],p->reg[2]}; setup(p,am_erlang,am_apply,triple,3); }
            Eterm before[]={p->reg[0],p->reg[1],p->reg[2]}; BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000; budget->remaining=budget->limit=credit; beam_work_domain_borrow(d,budget);
            const Export *result=fixed?beam_fixed_apply(p,1):beam_apply(p);
            if(!pass) { CHECK(p->status==BEAM_PROCESS_READY); required=credit-budget->remaining; CHECK(required>1 && required<20000); }
            else if(credit<required) CHECK(!result && p->status==BEAM_PROCESS_WORK_LIMIT && !memcmp(before,p->reg,sizeof(before)) && !p->fun_leases);
            else CHECK(p->status==BEAM_PROCESS_READY && !budget->remaining);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && !target->users);
        }
    }
}
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus status=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i) status=beam_process_run(p,1,100);
    return status;
}
static BeamProcess *invocation(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target,const char *name,int invalid)
{
    BeamProcess *p=create_at(w,host,name); Eterm value=TUPLE1(p->htop,make_small(42)); p->htop+=2;
    Eterm args=!strncmp(name,"fixed",5)?value:list(p,&value,1,NIL);
    p->reg[0]=TUPLE3(p->htop,invalid?NIL:target->name,atom(w,"one"),args); p->htop+=4;
    return p;
}
static void outcome(BeamWorld *w,BeamProcess *p,const char *name)
{
    Eterm result=beam_process_result(p);
    if(strstr(name,"call")) { CHECK(is_tuple(result) && arityval(*tuple_val(result))==2 && tuple_val(result)[1]==atom(w,"applied")); result=tuple_val(result)[2]; }
    CHECK(is_tuple(result) && arityval(*tuple_val(result))==1 && tuple_val(result)[1]==make_small(42));
}
static void execution(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target)
{
    const char *names[]={"list","list_call","list_last","fixed","fixed_call","external"};
    const BeamInstr ops[]={op_i_apply_only,op_i_apply,op_i_apply_last_Q,op_apply_last_tQ,op_apply_t,op_i_apply_only};
    BeamAllocDomain *d=w->space->domain;
    /* Intern fixture-only comparison atoms before taking the balance snapshot. */
    (void)atom(w,"applied"); size_t baseline=d->current;
    for(size_t n=0;n<6;++n) {
        BeamProcess *p=invocation(w,host,target,names[n],0);
        for(unsigned i=0;i<100 && p->i[0]!=ops[n];++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
        CHECK(p->i[0]==ops[n]);
        if(n==5) CHECK(p->i==w->space->apply_export.dispatch.addresses[0]);
        CHECK(run(p)==BEAM_PROCESS_DONE); outcome(w,p,names[n]);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); outcome(w,p,names[n]); beam_process_destroy(p);
        for(unsigned gc=0;gc<2;++gc) {
            p=invocation(w,host,target,names[n],1);
            if(gc) {
                for(unsigned i=0;i<100 && p->i[0]!=ops[n];++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
                CHECK(p->i[0]==ops[n]); fill(p);
            }
            CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg);
            if(gc && !strncmp(names[n],"fixed",5)) CHECK(p->collections>0);
            beam_process_destroy(p);
        }
        int allocated=0;
        for(size_t prefix=0;prefix<20 && !allocated;++prefix) {
            p=invocation(w,host,target,names[n],0);
            for(unsigned i=0;i<100 && p->i[0]!=ops[n];++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
            CHECK(p->i[0]==ops[n]); size_t limit=d->limit,live=d->current;
            Prefix state={d->system,prefix?prefix-1:0};
            if(!prefix) d->limit=live; else d->system=(BeamSystemAllocator){&state,allocate,release};
            BeamProcessStatus status=run(p); d->limit=limit; d->system=state.backing;
            if(status==BEAM_PROCESS_DONE) { CHECK(prefix>1); outcome(w,p,names[n]); allocated=1; }
            else CHECK(status==(prefix?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT) && !target->users && !p->fun_leases && d->current==live);
            beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline);
        }
        CHECK(allocated);
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            p=invocation(w,host,target,names[n],0); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000; budget->remaining=budget->limit=credit; beam_work_domain_borrow(d,budget);
            BeamProcessStatus status=run(p);
            if(!pass) { CHECK(status==BEAM_PROCESS_DONE); required=credit-budget->remaining; CHECK(required>1 && required<20000); }
            else if(credit<required) CHECK(status==BEAM_PROCESS_WORK_LIMIT);
            else CHECK(status==BEAM_PROCESS_DONE && !budget->remaining);
            if(status==BEAM_PROCESS_DONE) outcome(w,p,names[n]);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget);
        }
        CHECK(d->current==baseline && !target->users);
    }
}
static Eterm external_fun(BeamWorld *w,BeamProcess *p,BeamCodeModule *target)
{
    Export *entry=beam_export_find(w->space,target->name,atom(w,"one"),1); CHECK(entry);
    Uint cost=0; CHECK(beam_fun_retain_export(w->space,&p->fun_leases,entry,&cost)==BEAM_ALLOC_OK);
    BeamFun *fun=(BeamFun *)p->htop; fun->thing_word=BEAM_FUN_HEADER(1,0)|((Uint)1<<BEAM_FUN_KIND_SHIFT);
    fun->entry.exp=entry; p->htop+=BEAM_FUN_WORDS; return make_boxed((Eterm *)fun);
}
static void fun_error(BeamProcess *p,size_t count)
{
    CHECK(p->freason==BEAM_EXC_BADARITY && is_tuple(p->fvalue));
    Eterm *payload=tuple_val(p->fvalue); CHECK(arityval(*payload)==2 && beam_fun(payload[1]));
    Eterm args=payload[2]; for(size_t i=0;i<count;++i) { CHECK(is_list(args) && CAR(list_val(args))==make_small(i)); args=CDR(list_val(args)); }
    CHECK(is_nil(args));
}
static void fun_components(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current;
    const size_t counts[]={0,1,2,255,256,1022,1023,1024}; Eterm values[1024];
    for(size_t i=0;i<1024;++i) values[i]=make_small(i);
    for(unsigned invalid=0;invalid<2;++invalid) for(unsigned improper=0;improper<2;++improper)
    for(size_t n=0;n<sizeof(counts)/sizeof(*counts);++n) {
        BeamProcess *p=create(w,host); p->reg[0]=invalid?am_true:external_fun(w,p,target);
        p->reg[1]=list(p,values,counts[n],improper?am_true:NIL); Eterm before[]={p->reg[0],p->reg[1]};
        p->heap_reserved=7; fill(p); const BeamInstr *next=beam_apply_fun(p);
        if(counts[n]==1024 || improper) {
            CHECK(!next && p->freason==(counts[n]==1024?BEAM_EXC_SYSTEM_LIMIT:BEAM_EXC_BADARG));
            CHECK(!memcmp(before,p->reg,sizeof(before)) && !p->collections);
        } else if(invalid) CHECK(!next && p->freason==BEAM_EXC_BADFUN && p->fvalue==am_true);
        else if(counts[n]==1) CHECK(next && p->reg[0]==make_small(0) && !p->collections);
        else { CHECK(!next && p->collections && p->heap_reserved==7); fun_error(p,counts[n]); }
        beam_process_destroy(p); CHECK(d->current==baseline && !target->users);
    }
    {
        BeamProcess *p=create(w,host); p->reg[0]=external_fun(w,p,target);
        Eterm value=TUPLE2(p->htop,p->reg[0],make_small(42)); p->htop+=3; p->construction_root=value;
        Eterm args[]={value,value}; p->reg[1]=list(p,args,2,NIL); fill(p);
        CHECK(!beam_apply_fun(p) && p->freason==BEAM_EXC_BADARITY && p->collections);
        for(unsigned pass=0;pass<2;++pass) {
            Eterm *payload=tuple_val(p->fvalue); Eterm tail=payload[2];
            CHECK(beam_fun(payload[1]) && target->users==1);
            for(unsigned i=0;i<2;++i) {
                CHECK(is_list(tail) && CAR(list_val(tail))==p->construction_root);
                Eterm *item=tuple_val(CAR(list_val(tail))); CHECK(item[1]==payload[1] && item[2]==make_small(42)); tail=CDR(list_val(tail));
            }
            CHECK(is_nil(tail)); if(!pass) CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY);
        }
        beam_process_destroy(p); CHECK(d->current==baseline && !target->users);
    }
    for(unsigned kind=0;kind<2;++kind) {
        uint64_t cost=0;
        for(uint64_t pass=0;pass<=cost+1;++pass) {
            BeamProcess *p=create(w,host); p->reg[0]=external_fun(w,p,target); p->reg[1]=list(p,values,kind?2:1,NIL);
            if(kind) fill(p);
            BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); uint64_t credit=pass?pass-1:1000000;
            budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
            const BeamInstr *next=beam_apply_fun(p);
            if(!pass) { cost=credit-budget->remaining; CHECK(cost>1 && cost<20000); }
            if(!pass || credit==cost) { CHECK(p->status==BEAM_PROCESS_READY); if(kind) { CHECK(!next); fun_error(p,2); } else CHECK(next); if(pass) CHECK(!budget->remaining); }
            else CHECK(!next && p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && !target->users);
        }
    }
    int done=0;
    for(size_t prefix=0;prefix<20 && !done;++prefix) {
        BeamProcess *p=create(w,host); p->reg[0]=external_fun(w,p,target); p->reg[1]=list(p,values,2,NIL); fill(p);
        Eterm *heap=p->heap,*top=p->htop; size_t limit=d->limit,live=d->current;
        Prefix state={d->system,prefix?prefix-1:0}; if(!prefix) d->limit=live; else d->system=(BeamSystemAllocator){&state,allocate,release};
        CHECK(!beam_apply_fun(p)); d->limit=limit; d->system=state.backing;
        if(p->status==BEAM_PROCESS_READY) { fun_error(p,2); CHECK(p->collections); done=1; }
        else CHECK(p->status==(prefix?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT) && p->freason==BEAM_EXC_NULL && p->heap==heap && p->htop==top && !p->collections && d->current==live);
        beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline && !target->users);
    }
    CHECK(done);
    const char *names[]={"fun_list","fun_call","fun_last","fun_external","fun_dynamic"};
    const BeamInstr ops[]={op_i_apply_fun_only,op_i_apply_fun,op_i_apply_fun_last_Q,op_i_apply_fun_only,op_i_apply_fun_only};
    for(size_t n=0;n<5;++n) {
        uint64_t cost=0;
        for(unsigned mode=0;mode<4;++mode) {
            BeamProcess *p=create_at(w,host,names[n]); Eterm fun=external_fun(w,p,target),value=TUPLE1(p->htop,make_small(42)); p->htop+=2;
            Eterm args=list(p,&value,1,NIL); p->reg[0]=TUPLE2(p->htop,fun,args); p->htop+=3;
            BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); uint64_t credit=!mode?1000000:mode==1?cost:mode==2?cost-1:0;
            budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
            if(!mode) {
                for(unsigned step=0;step<100 && *p->i!=ops[n];++step) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
                CHECK(*p->i==ops[n]); if(n>=3) CHECK(p->i==w->space->apply_fun_export.dispatch.addresses[0]);
            }
            BeamProcessStatus status=run(p);
            if(mode<2) { CHECK(status==BEAM_PROCESS_DONE); outcome(w,p,names[n]); if(!mode) { cost=credit-budget->remaining; CHECK(cost>1); } else CHECK(!budget->remaining); }
            else CHECK(status==BEAM_PROCESS_WORK_LIMIT);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            if(mode<2) { CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); outcome(w,p,names[n]); }
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && !target->users);
        }
    }
    BeamProcess *denied=create_at(w,host,"fun_denied"); CHECK(run(denied)==BEAM_PROCESS_CAPABILITY_DENIED);
    CHECK(denied->capability_failure && !strcmp(denied->capability_failure->function,"display") && denied->capability_failure->arity==1);
    beam_process_destroy(denied); CHECK(d->current==baseline);
    puts("CORE_APPLY_FUN_OK argument_limits=true badfun=true moving_badarity=true precedence=true opcode_variants=true native_export=true work_prefixes=true allocation_prefixes=true memory_limit=true code_leases=true reclaimed=true");
}
int main(int argc,char **argv)
{
    CHECK(argc==3); BeamEngine *engine; BeamWorld *world;
    Memory memory={0}; BeamSystemAllocator allocator={&memory,owned_allocate,owned_release};
    CHECK(beam_engine_create(&allocator,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&world)==BEAM_WORLD_OK); beam_engine_enter(engine);
    BeamCodeModule *host=load(world,argv[1]),*target=load(world,argv[2]);
    semantics(world,host,target); fixed_error(world,host); lifetime(world,host,target); boundaries(world,host,target); execution(world,host,target); fun_components(world,host,target);
    beam_engine_leave(engine); BeamReclamation *reclamation;
    CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK && beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK); beam_reclamation_release(reclamation); beam_world_release(world);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!memory.live && !memory.bytes);
    puts("CORE_APPLY_COMPONENTS_OK nested=true fixed=true argument_limits=true moving_badarg=true code_pc_stack_leases=true allocation_work_prefixes=true balanced=true instruction_dispatch=true external_apply_export=true"); return 0;
}
