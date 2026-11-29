/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "big.h"
#include <fenv.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"float:%d: %s\n",__LINE__,#x); abort(); } } while(0)
typedef struct { Eterm digits[18];size_t count;int negative,badarg;uint64_t bits; } Vector;
static Vector vector(const char *hex,const char *answer)
{
    Vector v={0};v.negative=*hex=='-';if(v.negative)++hex;
    size_t length=strlen(hex);CHECK(length && length<=sizeof(v.digits)*2);
    v.count=(length+15)/16;
    for(size_t i=0;i<length;++i) {
        char c=hex[length-1-i];unsigned digit=c>='0' && c<='9'?(unsigned)(c-'0'):c>='a' && c<='f'?(unsigned)(c-'a'+10):16;
        CHECK(digit<16);v.digits[i/16]|=(Eterm)digit<<((i%16)*4);
    }
    CHECK(v.count==1 || v.digits[v.count-1]);
    v.badarg=!strcmp(answer,"badarg");
    if(!v.badarg) { CHECK(strlen(answer)==16);char *end;v.bits=strtoull(answer,&end,16);CHECK(!*end); }
    return v;
}
static int small(const Vector *v)
{ return v->count==1 && v->digits[0]<=(v->negative?(Uint)MAX_SMALL+1:(Uint)MAX_SMALL); }
static Eterm small_value(const Vector *v)
{ return make_small(v->negative?-(Sint)v->digits[0]:(Sint)v->digits[0]); }
static Eterm atom(BeamWorld *w,const char *s)
{ Eterm t;CHECK(beam_atoms_find(w->space->atoms,s,strlen(s),&t)==BEAM_ATOM_OK);return t; }
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,const char *name,const Vector *v,int full)
{
    BeamCodeEntry *entry;BeamProcess *p;Eterm args[2]={NIL,NIL};int dynamic=!strcmp(name,"dynamic");
    CHECK(beam_code_entry_acquire(w->space,m->name,atom(w,name),dynamic?2:1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,args,dynamic?2:1,1024,&p)==BEAM_PROCESS_READY);beam_code_entry_release(entry);
    Eterm value;
    if(small(v)) value=small_value(v);
    else { p->htop[0]=_make_header(v->count,v->negative?NEG_BIG_SUBTAG:POS_BIG_SUBTAG);memcpy(p->htop+1,v->digits,v->count*sizeof(Eterm));value=make_boxed(p->htop);p->htop+=v->count+1; }
    p->construction_root=p->reg[dynamic?1:0]=value;if(dynamic)p->reg[0]=am_float;
    p->heap_reserved=11;if(full)while(p->htop<p->stop-S_RESERVED-p->heap_reserved)*p->htop++=NIL;
    return p;
}
static BeamProcess *create_binary(BeamWorld *w,BeamCodeModule *m,const char *name,Sint left,Sint right)
{
    BeamCodeEntry *entry; BeamProcess *p; Eterm args[2]={make_small(left),make_small(right)};
    CHECK(beam_code_entry_acquire(w->space,m->name,atom(w,name),2,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,args,2,1024,&p)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry); p->heap_reserved=11;
    return p;
}
static void source(BeamProcess *p,const Vector *v)
{
    Eterm t=p->construction_root;
    if(small(v)) CHECK(t==small_value(v));
    else { CHECK(beam_is_big(t) && beam_big_size(t)==v->count);CHECK((*boxed_val(t)&_TAG_HEADER_MASK)==(v->negative?NEG_BIG_SUBTAG:POS_BIG_SUBTAG));CHECK(!memcmp(boxed_val(t)+1,v->digits,v->count*sizeof(Eterm))); }
}
static void result(Eterm value,const Vector *v)
{
    CHECK(is_boxed(value) && *boxed_val(value)==_make_header(1,FLOAT_SUBTAG));uint64_t bits;memcpy(&bits,boxed_val(value)+1,sizeof(bits));CHECK(bits==v->bits);
}
static BeamProcessStatus run(BeamProcess *p)
{ BeamProcessStatus s=BEAM_PROCESS_READY;for(unsigned i=0;i<1000 && (s==BEAM_PROCESS_READY || s==BEAM_PROCESS_YIELDED);++i)s=beam_process_run(p,1,100);return s; }
static void *deny(void *c,size_t n) { (void)c;(void)n;return NULL; }
static void semantics(BeamWorld *w,BeamCodeModule *m,const Vector *v)
{
    const int modes[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO};fenv_t saved;CHECK(!fegetenv(&saved));
    for(unsigned mode=0;mode<4;++mode) {
        BeamProcess *p=create(w,m,"identity",v,1);
        CHECK(!fesetround(modes[mode]) && !feclearexcept(FE_ALL_EXCEPT) && !feraiseexcept(FE_INVALID|FE_DIVBYZERO));int flags=fetestexcept(FE_ALL_EXCEPT);
        Eterm value=beam_bif_float_1(p,p->reg,NULL);
        CHECK(fegetround()==modes[mode] && fetestexcept(FE_ALL_EXCEPT)==flags && p->heap_reserved==11);source(p,v);
        if(v->badarg) CHECK(is_non_value(value) && p->freason==BEAM_EXC_BADARG && !p->collections);
        else {
            result(value,v);CHECK(p->collections);p->reg[0]=value;
            BeamAllocDomain *d=w->space->domain;BeamSystemAllocator allocator=d->system;size_t limit=d->limit;Eterm *top=p->htop;
            d->system.allocate=deny;d->limit=d->current;
            CHECK(beam_bif_float_1(p,p->reg,NULL)==value && p->last_native_cost==1 && p->htop==top);
            d->system=allocator;d->limit=limit;
        }
        beam_process_destroy(p);
    }
    CHECK(!fesetenv(&saved));
    const char *names[]={"body","kept","dynamic"};
    for(unsigned i=0;i<3;++i) {
        BeamProcess *p=create(w,m,names[i],v,0);BeamProcessStatus s=run(p);
        if(v->badarg) CHECK(s==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg);
        else { CHECK(s==BEAM_PROCESS_DONE);result(beam_process_result(p),v);CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE);result(beam_process_result(p),v); }
        source(p,v);beam_process_destroy(p);
    }
}
typedef struct { BeamSystemAllocator system; size_t remaining; } AllocationPrefix;
static void *prefix_allocate(void *context,size_t bytes)
{
    AllocationPrefix *prefix=context; if(!prefix->remaining) return NULL;
    --prefix->remaining; return prefix->system.allocate(prefix->system.context,bytes);
}
static void prefix_release(void *context,void *memory)
{ AllocationPrefix *prefix=context; prefix->system.release(prefix->system.context,memory); }
static void failures(BeamWorld *w,BeamCodeModule *m,const Vector *v)
{
    BeamAllocDomain *d=w->space->domain;size_t baseline=d->current,blocks=d->block_count;
    for(unsigned mode=0;mode<2;++mode) {
        BeamProcess *p=create(w,m,"guarded",v,1);BeamSystemAllocator allocator=d->system;size_t limit=d->limit;
        if(mode)d->limit=d->current;else d->system.allocate=deny;
        CHECK(run(p)==(mode?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY));CHECK(p->last_native_cost>=129);source(p,v);
        d->system=allocator;d->limit=limit;beam_alloc_domain_begin_operation(d);beam_process_destroy(p);CHECK(d->current==baseline && d->block_count==blocks);
    }
    int succeeded=0;
    for(size_t allowance=0;allowance<64 && !succeeded;++allowance) {
        BeamProcess *p=create(w,m,"identity",v,1); AllocationPrefix prefix={d->system,allowance};
        d->system=(BeamSystemAllocator){&prefix,prefix_allocate,prefix_release};
        Eterm value=beam_bif_float_1(p,p->reg,NULL);
        if(is_non_value(value)) CHECK(p->status==BEAM_PROCESS_NO_MEMORY);
        else { result(value,v); succeeded=1; }
        source(p,v); CHECK(p->heap_reserved==11); d->system=prefix.system;
        beam_alloc_domain_begin_operation(d);beam_process_destroy(p);CHECK(d->current==baseline && d->block_count==blocks);
    }
    CHECK(succeeded);
    uint64_t required=0;
    for(uint64_t pass=0;pass<=required+1;++pass) {
        BeamProcess *p=create(w,m,"guarded",v,1);BeamWorkBudget *b=beam_work_budget_create(w);CHECK(b);
        uint64_t credit=pass?pass-1:1000000;b->remaining=b->limit=credit;beam_work_domain_borrow(d,b);BeamProcessStatus s=run(p);
        if(!pass) { CHECK(s==BEAM_PROCESS_DONE);required=credit-b->remaining;CHECK(required>129 && required<100000); }
        else if(credit<required)CHECK(s==BEAM_PROCESS_WORK_LIMIT);
        else CHECK(s==BEAM_PROCESS_DONE && !b->remaining);
        source(p,v);beam_work_domain_borrow(d,NULL);beam_work_domain_clear_failure(d);beam_alloc_domain_begin_operation(d);beam_process_destroy(p);beam_work_budget_release(b);
        CHECK(d->current==baseline && d->block_count==blocks);
    }
}
int main(int argc,char **argv)
{
    CHECK(argc==3);FILE *f=fopen(argv[1],"rb");CHECK(f && !fseek(f,0,SEEK_END));long n=ftell(f);CHECK(n>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)n);CHECK(bytes && fread(bytes,1,(size_t)n,f)==(size_t)n && !fclose(f));
    BeamEngine *e;BeamWorld *w;CHECK(beam_engine_create(NULL,&e)==BEAM_ENGINE_OK && beam_world_create(e,&w)==BEAM_WORLD_OK);beam_engine_enter(e);
    BeamCodeModule *m;BeamBeamError error;BeamCodeStatus status=beam_code_load(w->space,bytes,(size_t)n,&m,&error);
    if(status!=BEAM_CODE_OK)fprintf(stderr,"load=%d stage=%s offset=%zu\n",status,error.stage,error.offset);
    CHECK(status==BEAM_CODE_OK);free(bytes);
    Vector one=vector("1","3ff0000000000000"),negative_one=vector("-1","bff0000000000000");
    BeamProcess *operation=create(w,m,"negate",&one,0);
    CHECK(run(operation)==BEAM_PROCESS_DONE);result(beam_process_result(operation),&negative_one);beam_process_destroy(operation);
    operation=create_binary(w,m,"add",2,3);
    CHECK(run(operation)==BEAM_PROCESS_DONE);Vector five=vector("0","4014000000000000");
    result(beam_process_result(operation),&five);beam_process_destroy(operation);
    operation=create_binary(w,m,"subtract",5,2);
    CHECK(run(operation)==BEAM_PROCESS_DONE);Vector three=vector("0","4008000000000000");
    result(beam_process_result(operation),&three);beam_process_destroy(operation);
    FILE *oracle=fopen(argv[2],"r");CHECK(oracle);char hex[320],answer[17];unsigned rows=0;
    int parsed;
    while((parsed=fscanf(oracle,"%319s %16s",hex,answer))==2) { Vector v=vector(hex,answer);semantics(w,m,&v);++rows; }
    CHECK(parsed==EOF && feof(oracle) && !fclose(oracle) && rows>1000);
    Vector zero=vector("0","0000000000000000"),big=vector("10000000000000000","43f0000000000000");failures(w,m,&zero);failures(w,m,&big);
    for(unsigned guard=0;guard<2;++guard) {
        BeamProcess *p=create(w,m,guard?"guarded":"body",&zero,0);p->reg[0]=NIL;
        CHECK(run(p)==(guard?BEAM_PROCESS_DONE:BEAM_PROCESS_EXCEPTION));CHECK(guard?beam_process_result(p)==am_no:p->exception_value==am_badarg);beam_process_destroy(p);
    }
    beam_engine_leave(e);BeamReclamation *r;CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK);beam_reclamation_release(r);
    BeamWorldResourceUsage usage;CHECK(beam_world_resource_usage(w,&usage)==BEAM_WORLD_OK && usage.closed && !usage.current);beam_world_release(w);
    CHECK(beam_engine_shutdown(e)==BEAM_ENGINE_OK);beam_engine_release(e);
    printf("CORE_FLOAT_OK vectors=%u native_rounding=true overflow_badarg=true identity=true fenv=true gc=true credit=true guards_resources=true reclaimed=true\n",rows);
}
