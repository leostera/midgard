/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "big.h"
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef enum { FLOOR_MODE, CEIL_MODE, TRUNC_MODE, ROUND_MODE } RoundingMode;
static RoundingMode operation=FLOOR_MODE;
static const char *operation_name="floor";
static Eterm (*rounding_bif)(BeamProcess *,Eterm *,const BeamInstr *)=beam_bif_floor_1;
/* Independent integer/bit oracle, not the production floating scaling loop. */
static void expected(Eterm result,uint64_t bits)
{
    uint64_t limbs[16]={0},fraction=bits&UINT64_C(0xfffffffffffff); unsigned exponent=(unsigned)((bits>>52)&2047); int negative=(int)(bits>>63);
    int e=(int)exponent-1023; uint64_t mant=fraction|(exponent?UINT64_C(1)<<52:0);
    if(e<0) {
        if(operation==ROUND_MODE) limbs[0]=e==-1?1:0;
        else if(mant && ((operation==FLOOR_MODE && negative) || (operation==CEIL_MODE && !negative))) limbs[0]=1;
    } else if(e<52) {
        unsigned shift=52-(unsigned)e; uint64_t remainder=mant&((UINT64_C(1)<<shift)-1);
        limbs[0]=mant>>shift;
        if((operation==ROUND_MODE && remainder>=(UINT64_C(1)<<(shift-1))) ||
           (remainder && ((operation==FLOOR_MODE && negative) || (operation==CEIL_MODE && !negative)))) ++limbs[0];
    }
    else {
        unsigned shift=(unsigned)e-52,index=shift/64,offset=shift%64; limbs[index]=mant<<offset;
        if(offset && (mant>>(64-offset))) { CHECK(index+1<16); limbs[index+1]=mant>>(64-offset); }
    }
    size_t count=16; while(count>1 && !limbs[count-1]) --count;
    int force_big=bits==UINT64_C(0xc3a0000000000000); /* Native strict MIN_SMALL threshold. */
    if(!force_big && count==1 && limbs[0]<=(negative?(Uint)MAX_SMALL+1:(Uint)MAX_SMALL)) {
        CHECK(result==make_small(negative?-(Sint)limbs[0]:(Sint)limbs[0])); return;
    }
    CHECK(beam_is_big(result) && beam_big_size(result)==count);
    CHECK((*boxed_val(result)&_TAG_HEADER_MASK)==(negative?NEG_BIG_SUBTAG:POS_BIG_SUBTAG));
    CHECK(!memcmp(boxed_val(result)+1,limbs,count*sizeof(*limbs)));
}
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m,const char *name,uint64_t bits,int gc)
{
    Eterm function,values[2]={NIL,NIL}; BeamCodeEntry *entry; BeamProcess *p;
    int dynamic=!strcmp(name,"dynamic"); size_t arity=dynamic?2:1;
    CHECK(beam_atoms_find(w->space->atoms,name,strlen(name),&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,m->name,function,arity,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,values,arity,1024,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    p->htop[0]=_make_header(1,FLOAT_SUBTAG); memcpy(p->htop+1,&bits,sizeof(bits));
    p->construction_root=p->reg[dynamic?1:0]=make_boxed(p->htop); p->htop+=2;
    if(dynamic) CHECK(beam_atoms_find(w->space->atoms,operation_name,strlen(operation_name),&p->reg[0])==BEAM_ATOM_OK);
    p->heap_reserved=13;
    if(gc) while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL;
    return p;
}
static void source(BeamProcess *p,uint64_t bits)
{ uint64_t actual; memcpy(&actual,boxed_val(p->construction_root)+1,sizeof(actual)); CHECK(actual==bits); }
static BeamProcessStatus run(BeamProcess *p)
{ BeamProcessStatus s=BEAM_PROCESS_READY; for(unsigned i=0;i<1000 && (s==BEAM_PROCESS_READY || s==BEAM_PROCESS_YIELDED);++i) s=beam_process_run(p,1,100); return s; }
static const uint64_t vectors[]={0,UINT64_C(0x8000000000000000),1,UINT64_C(0x8000000000000001),
    UINT64_C(0x3fdfffffffffffff),UINT64_C(0x3fe0000000000000),UINT64_C(0x3fe0000000000001),
    UINT64_C(0xbfdfffffffffffff),UINT64_C(0xbfe0000000000000),UINT64_C(0xbfe0000000000001),
    UINT64_C(0x3ff8000000000000),UINT64_C(0xbff8000000000000),
    UINT64_C(0x3ff4000000000000),UINT64_C(0xbff4000000000000),UINT64_C(0x3fefffffffffffff),UINT64_C(0xbfefffffffffffff),
    UINT64_C(0x439fffffffffffff),UINT64_C(0x43a0000000000000),UINT64_C(0xc39fffffffffffff),UINT64_C(0xc3a0000000000000),
    UINT64_C(0xc3a0000000000001),UINT64_C(0x43f0000000000000),UINT64_C(0x4630000000000000),
    UINT64_C(0x7fefffffffffffff),UINT64_C(0xffefffffffffffff)};
static void *deny(void *ctx,size_t bytes);
static void semantics(BeamWorld *w,BeamCodeModule *m)
{
    const int modes[]={FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO}; fenv_t saved; CHECK(!fegetenv(&saved));
    for(size_t i=0;i<sizeof(vectors)/sizeof(*vectors);++i) for(unsigned mode=0;mode<4;++mode) {
        BeamProcess *p=create(w,m,"identity",vectors[i],1);
        CHECK(!fesetround(modes[mode]) && !feclearexcept(FE_ALL_EXCEPT) && !feraiseexcept(FE_INVALID|FE_DIVBYZERO));
        int flags=fetestexcept(FE_ALL_EXCEPT); Eterm result=rounding_bif(p,p->reg,NULL);
        CHECK(fegetround()==modes[mode] && fetestexcept(FE_ALL_EXCEPT)==flags && p->heap_reserved==13);
        expected(result,vectors[i]); source(p,vectors[i]);
        if(beam_is_big(result)) CHECK(p->collections);
        p->reg[0]=result;
        BeamAllocDomain *d=w->space->domain; BeamSystemAllocator allocator=d->system; size_t limit=d->limit;
        d->system.allocate=deny; d->limit=d->current;
        Eterm *top=p->htop; size_t collections=p->collections;
        CHECK(rounding_bif(p,p->reg,NULL)==result && p->last_native_cost==1 && p->htop==top && p->collections==collections);
        d->system=allocator; d->limit=limit; beam_process_destroy(p);
    }
    CHECK(!fesetenv(&saved));
    const uint64_t mantissas[]={0,1,UINT64_C(0xfffffffffffff)};
    for(unsigned exponent=0;exponent<2047;exponent+=17) for(unsigned sign=0;sign<2;++sign) for(unsigned mant=0;mant<3;++mant) {
        uint64_t bits=((uint64_t)sign<<63)|((uint64_t)exponent<<52)|mantissas[mant];
        BeamProcess *p=create(w,m,"identity",bits,1); Eterm result=rounding_bif(p,p->reg,NULL);
        expected(result,bits); source(p,bits); CHECK(p->heap_reserved==13); beam_process_destroy(p);
    }
    const char *names[]={"body","kept","dynamic"};
    for(unsigned name=0;name<(operation==FLOOR_MODE?2u:3u);++name) for(size_t i=0;i<sizeof(vectors)/sizeof(*vectors);++i) {
        BeamProcess *p=create(w,m,names[name],vectors[i],0); CHECK(run(p)==BEAM_PROCESS_DONE); expected(beam_process_result(p),vectors[i]);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); expected(beam_process_result(p),vectors[i]); source(p,vectors[i]); beam_process_destroy(p);
    }
    BeamProcess *p=create(w,m,"guarded",operation==FLOOR_MODE?UINT64_C(0xbff4000000000000):UINT64_C(0xc002000000000000),0); CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==am_yes); beam_process_destroy(p);
    p=create(w,m,"guarded",0,0); p->reg[0]=am_ok; CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==am_no); beam_process_destroy(p);
    p=create(w,m,"body",0,0); p->reg[0]=NIL; CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
}
static void *deny(void *ctx,size_t bytes) { (void)ctx; (void)bytes; return NULL; }
typedef struct { BeamSystemAllocator system; size_t remaining; } AllocationPrefix;
static void *prefix_allocate(void *context,size_t bytes)
{
    AllocationPrefix *prefix=context;
    if(!prefix->remaining) return NULL;
    --prefix->remaining; return prefix->system.allocate(prefix->system.context,bytes);
}
static void prefix_release(void *context,void *memory)
{ AllocationPrefix *prefix=context; prefix->system.release(prefix->system.context,memory); }
static void guard_failures(BeamWorld *w,BeamCodeModule *m)
{
    BeamAllocDomain *d=w->space->domain;
    for(unsigned mode=0;mode<3;++mode) {
        BeamProcess *p=create(w,m,"guarded",UINT64_C(0x7fefffffffffffff),1);
        BeamSystemAllocator allocator=d->system; size_t limit=d->limit;
        BeamWorkBudget *budget=NULL;
        if(mode==0) d->system.allocate=deny;
        if(mode==1) d->limit=d->current;
        if(mode==2) {
            budget=beam_work_budget_create(w); CHECK(budget); budget->limit=budget->remaining=65;
            beam_work_domain_borrow(d,budget);
        }
        CHECK(run(p)==(mode==0?BEAM_PROCESS_NO_MEMORY:mode==1?BEAM_PROCESS_LIMIT:BEAM_PROCESS_WORK_LIMIT));
        if(mode<2) CHECK(p->last_native_cost>=65); /* Allocation denial actually reached the BIF. */
        source(p,UINT64_C(0x7fefffffffffffff)); d->system=allocator; d->limit=limit;
        beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_process_destroy(p); if(budget) beam_work_budget_release(budget);
    }
    uint64_t required=0;
    for(uint64_t pass=0;pass<=required+1;++pass) {
        BeamProcess *p=create(w,m,"guarded",UINT64_C(0x7fefffffffffffff),1);
        BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
        uint64_t credit=pass?pass-1:1000000; budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
        BeamProcessStatus status=run(p);
        if(!pass) { CHECK(status==BEAM_PROCESS_DONE); required=credit-budget->remaining; CHECK(required>65 && required<100000); }
        else if(credit<required) CHECK(status==BEAM_PROCESS_WORK_LIMIT);
        else CHECK(status==BEAM_PROCESS_DONE && beam_process_result(p)==am_no && !budget->remaining);
        source(p,UINT64_C(0x7fefffffffffffff));
        beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_process_destroy(p); beam_work_budget_release(budget);
    }
}
static void prefixes(BeamWorld *w,BeamCodeModule *m,uint64_t bits,int boxed)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count;
    for(unsigned mode=0;mode<3;++mode) {
        BeamProcess *p=create(w,m,"identity",bits,1); size_t limit=d->limit; BeamSystemAllocator system=d->system;
        if(mode==0) d->limit=d->current; if(mode==1) d->system.allocate=deny;
        Eterm result=rounding_bif(p,p->reg,NULL);
        if(boxed && mode<2) CHECK(is_non_value(result) && p->status==(mode?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT));
        else expected(result,bits);
        CHECK(p->heap_reserved==13); source(p,bits); d->system=system; d->limit=limit;
        beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline && d->block_count==blocks);
    }
    int succeeded=0;
    for(size_t allowance=0;allowance<64 && !succeeded;++allowance) {
        BeamProcess *p=create(w,m,"identity",bits,1);
        AllocationPrefix prefix={d->system,allowance};
        d->system=(BeamSystemAllocator){&prefix,prefix_allocate,prefix_release};
        Eterm result=rounding_bif(p,p->reg,NULL);
        if(is_non_value(result)) CHECK(p->status==BEAM_PROCESS_NO_MEMORY);
        else { expected(result,bits); succeeded=1; }
        source(p,bits); CHECK(p->heap_reserved==13); d->system=prefix.system;
        beam_alloc_domain_begin_operation(d); beam_process_destroy(p); CHECK(d->current==baseline && d->block_count==blocks);
    }
    CHECK(succeeded);
    for(int gc=0;gc<2;++gc) {
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            BeamProcess *p=create(w,m,"identity",bits,gc); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass?pass-1:1000000; budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
            Eterm result=rounding_bif(p,p->reg,NULL);
            if(!pass) { expected(result,bits); required=credit-budget->remaining; CHECK(required>1 && required<100000); }
            else if(credit<required) CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT);
            else { expected(result,bits); CHECK(!budget->remaining); }
            source(p,bits); CHECK(p->heap_reserved==13);
            beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(d->current==baseline && d->block_count==blocks);
        }
    }
}
int main(int argc,char **argv)
{
    CHECK(argc==2 || argc==3);
    if(argc==3) {
        operation_name=argv[2];
        if(!strcmp(operation_name,"ceil")) { operation=CEIL_MODE; rounding_bif=beam_bif_ceil_1; }
        else if(!strcmp(operation_name,"trunc")) { operation=TRUNC_MODE; rounding_bif=beam_bif_trunc_1; }
        else { CHECK(!strcmp(operation_name,"round")); operation=ROUND_MODE; rounding_bif=beam_bif_round_1; }
    }
    FILE *f=fopen(argv[1],"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK);
    beam_engine_enter(engine); BeamCodeModule *m; BeamBeamError error; CHECK(beam_code_load(w->space,bytes,(size_t)size,&m,&error)==BEAM_CODE_OK); free(bytes);
    size_t baseline=w->space->domain->current; semantics(w,m); guard_failures(w,m); prefixes(w,m,UINT64_C(0xbff4000000000000),0); prefixes(w,m,UINT64_C(0x7fefffffffffffff),1);
    CHECK(w->space->domain->current==baseline); beam_engine_leave(engine);
    BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    printf("CORE_ROUNDING_OK operation=%s actual_bif=true body_guards_y=true ieee_bits=true native_min_boundary=true max_finite=true integer_identity=true fenv_preserved=true moving_gc=true allocation_work_prefixes=true balanced=true\n",operation_name); return 0;
}
