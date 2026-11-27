/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "binary.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static size_t encode(const uint32_t *chars,size_t count,unsigned char bytes[1020])
{
    size_t n=0; CHECK(count<=255);
    for(size_t i=0;i<count;++i) {
        uint32_t c=chars[i];
        if(c<0x80) bytes[n++]=(unsigned char)c;
        else if(c<0x800) { bytes[n++]=0xc0|(c>>6); bytes[n++]=0x80|(c&63); }
        else if(c<0x10000) { bytes[n++]=0xe0|(c>>12); bytes[n++]=0x80|((c>>6)&63); bytes[n++]=0x80|(c&63); }
        else { bytes[n++]=0xf0|(c>>18); bytes[n++]=0x80|((c>>12)&63); bytes[n++]=0x80|((c>>6)&63); bytes[n++]=0x80|(c&63); }
    }
    return n;
}
static Eterm intern(BeamWorld *w,const uint32_t *chars,size_t count)
{
    unsigned char bytes[1020]; size_t size=encode(chars,count,bytes); Eterm value;
    CHECK(beam_atoms_intern(w->space->atoms,bytes,size,&value)==BEAM_ATOM_OK); return value;
}
static BeamProcess *create(BeamWorld *w,BeamCodeModule *module,const char *name,Eterm arg)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_atoms_find(w->space->atoms,name,strlen(name),&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,module->name,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&arg,1,2048,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); return p;
}
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus status=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i) status=beam_process_run(p,1,100);
    return status;
}
static void enter_bif(BeamProcess *p)
{
    for(unsigned i=0;i<100 && p->i[0]!=op_call_bif_W;++i) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
    CHECK(p->i[0]==op_call_bif_W);
}
static void fill(BeamProcess *p)
{ while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL; }
static void text(Eterm list,const uint32_t *chars,size_t count)
{
    for(size_t i=0;i<count;++i) { CHECK(is_list(list) && list_val(list)[0]==make_small(chars[i])); list=list_val(list)[1]; }
    CHECK(is_nil(list));
}
static Eterm characters(BeamProcess *p,const uint32_t *chars,size_t count,Eterm tail)
{
    CHECK(beam_heap_reserve(p,2*count,1));
    for(size_t i=count;i;--i) { tail=CONS(p->htop,make_small(chars[i-1]),tail); p->htop+=2; }
    return tail;
}
static void vector(BeamWorld *w,BeamCodeModule *module,const uint32_t *chars,size_t count)
{
    Eterm name=intern(w,chars,count); size_t atoms=beam_atoms_count(w->space->atoms),baseline=w->space->domain->current;
    for(unsigned gc=0;gc<2;++gc) {
        BeamProcess *p=create(w,module,"convert",name); enter_bif(p); if(gc) fill(p);
        CHECK(run(p)==BEAM_PROCESS_DONE); text(beam_process_result(p),chars,count);
        if(gc && count) CHECK(p->collections>0);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); text(beam_process_result(p),chars,count); beam_process_destroy(p);
        /* Direct helper contract: retain outstanding heap credit, including
         * across collection, and leave the immediate atom operand unchanged. */
        p=create(w,module,"convert",name); p->heap_reserved=17; if(gc) fill(p);
        Eterm result=beam_bif_atom_to_list_1(p,p->reg,NULL);
        CHECK(!is_non_value(result) && p->reg[0]==name && p->heap_reserved==17); text(result,chars,count);
        p->reg[0]=result; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY); text(p->reg[0],chars,count);
        CHECK(beam_bif_list_to_existing_atom_1(p,p->reg,NULL)==name);
        CHECK(beam_bif_list_to_atom_1(p,p->reg,NULL)==name); beam_process_destroy(p);
        for(unsigned existing=0;existing<2;++existing) {
            p=create(w,module,existing?"existing":"from_list",NIL);
            p->reg[0]=characters(p,chars,count,NIL);
            if(gc) CHECK(beam_process_collect_live(p,0,1));
            CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==name); beam_process_destroy(p);
        }
        CHECK(w->space->domain->current==baseline && beam_atoms_count(w->space->atoms)==atoms);
    }
    unsigned char expected[1020]; size_t size=encode(chars,count,expected);
    BeamProcess *p=create(w,module,"utf8",name); CHECK(run(p)==BEAM_PROCESS_DONE); BeamBitstringView view;
    CHECK(beam_bitstring_view(beam_process_result(p),&view) && !view.bit_offset && view.bit_size==size*8);
    CHECK(!size || !memcmp(view.data,expected,size)); beam_process_destroy(p);
    CHECK(w->space->domain->current==baseline);
}
typedef struct { BeamSystemAllocator backing; size_t remaining; } Prefix;
static void *allocate(void *context,size_t bytes)
{ Prefix *p=context; if(!p->remaining) return NULL; --p->remaining; return p->backing.allocate(p->backing.context,bytes); }
static void release(void *context,void *ptr)
{ Prefix *p=context; p->backing.release(p->backing.context,ptr); }
static void failures(BeamWorld *w,BeamCodeModule *module,Eterm name,const uint32_t *chars,size_t count)
{
    BeamAllocDomain *domain=w->space->domain; size_t baseline=domain->current;
    for(unsigned execution=0;execution<2;++execution) {
      int done=0;
      for(size_t attempt=0;attempt<20 && !done;++attempt) {
        BeamProcess *p=create(w,module,"convert",name);
        if(execution) enter_bif(p); else p->heap_reserved=17;
        size_t credit=p->heap_reserved; fill(p);
        Eterm *heap=p->htop; size_t live=domain->current,limit=domain->limit;
        Prefix prefix={domain->system,attempt?attempt-1:0};
        if(!attempt) domain->limit=live; else domain->system=(BeamSystemAllocator){&prefix,allocate,release};
        Eterm result;
        if(execution) { (void)run(p); result=beam_process_result(p); }
        else result=beam_bif_atom_to_list_1(p,p->reg,NULL);
        domain->limit=limit; domain->system=prefix.backing;
        CHECK(p->heap_reserved==credit);
        if(!execution || is_non_value(result)) CHECK(p->reg[0]==name);
        if(is_non_value(result)) {
            CHECK(p->status==(attempt?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT));
            CHECK(p->htop==heap && !p->collections && domain->current==live);
        } else { CHECK(attempt>1 && p->collections>0); text(result,chars,count); done=1; }
        beam_alloc_domain_begin_operation(domain); beam_process_destroy(p); CHECK(domain->current==baseline);
      }
      CHECK(done);
    }
    for(unsigned gc=0;gc<2;++gc) {
        uint64_t required=0;
        for(uint64_t pass=0;pass<=required+1;++pass) {
            BeamProcess *p=create(w,module,"convert",name); enter_bif(p); if(gc) fill(p);
            BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); uint64_t credit=pass?pass-1:1000000;
            budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget);
            BeamProcessStatus status=run(p);
            if(!pass) { CHECK(status==BEAM_PROCESS_DONE); required=credit-budget->remaining; CHECK(required>1 && required<20000); }
            else if(credit==required) CHECK(status==BEAM_PROCESS_DONE && budget->remaining==0);
            else CHECK(status==BEAM_PROCESS_WORK_LIMIT);
            if(status==BEAM_PROCESS_DONE) text(beam_process_result(p),chars,count);
            beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
            beam_process_destroy(p); beam_work_budget_release(budget); CHECK(domain->current==baseline);
        }
    }
}
static void list_atom_failures(BeamWorld *w,BeamWorld *peer,BeamCodeModule *module)
{
    BeamAllocDomain *domain=w->space->domain;
    uint32_t chars[256]; for(size_t i=0;i<256;++i) chars[i]=97;
    size_t atoms=beam_atoms_count(w->space->atoms),baseline=domain->current;
    for(unsigned existing=0;existing<2;++existing) for(unsigned kind=0;kind<11;++kind) {
        BeamProcess *p=create(w,module,existing?"existing":"from_list",NIL);
        size_t count=kind>=5?(kind==5?255:256):1;
        p->reg[0]=characters(p,chars,count,kind==5?am_false:NIL);
        if(kind==0) p->reg[0]=make_small(7);
        if(kind==1) CAR(list_val(p->reg[0]))=am_false;
        if(kind==2) CAR(list_val(p->reg[0]))=make_small(-1);
        if(kind==3) CAR(list_val(p->reg[0]))=make_small(0xd800);
        if(kind==4) CAR(list_val(p->reg[0]))=make_small(0x110000);
        if(kind==7 || kind==8) {
            Eterm tail=p->reg[0]; for(unsigned i=0;i<(kind==7?255u:254u);++i) tail=CDR(list_val(tail));
            CAR(list_val(tail))=am_false;
        }
        if(kind==9 || kind==10) {
            Eterm *hp=p->htop;
            if(kind==9) { double number=1.0; hp[0]=_make_header(1,FLOAT_SUBTAG); memcpy(hp+1,&number,sizeof(number)); p->htop+=2; }
            else { hp[0]=_make_header(2,POS_BIG_SUBTAG); hp[1]=0; hp[2]=1; p->htop+=3; }
            CAR(list_val(p->reg[0]))=make_boxed(hp);
        }
        Eterm reason=!existing && (kind==6 || kind==7)?am_system_limit:am_badarg;
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==reason);
        beam_process_destroy(p); CHECK(beam_atoms_count(w->space->atoms)==atoms && domain->current==baseline);
    }
    uint32_t fresh[]={0x10ffff,108,105,115,116,0,113}; unsigned char bytes[1020];
    size_t size=encode(fresh,7,bytes); Eterm atom;
    CHECK(beam_atoms_find(w->space->atoms,bytes,size,&atom)==BEAM_ATOM_NOT_FOUND);
    BeamProcess *p=create(w,module,"existing",NIL); p->reg[0]=characters(p,fresh,7,NIL);
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
    CHECK(beam_atoms_count(w->space->atoms)==atoms && domain->current==baseline);
    int done=0;
    for(size_t attempt=0;attempt<20 && !done;++attempt) {
        p=create(w,module,"from_list",NIL); p->reg[0]=characters(p,fresh,7,NIL);
        Eterm input=p->reg[0]; size_t live=domain->current,limit=domain->limit;
        Prefix prefix={domain->system,attempt?attempt-1:0};
        if(!attempt) domain->limit=live; else domain->system=(BeamSystemAllocator){&prefix,allocate,release};
        Eterm result=beam_bif_list_to_atom_1(p,p->reg,NULL);
        domain->limit=limit; domain->system=prefix.backing;
        CHECK(p->reg[0]==input);
        if(is_non_value(result)) {
            CHECK(p->status==(attempt?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT));
            CHECK(domain->current==live && beam_atoms_count(w->space->atoms)==atoms);
            CHECK(beam_atoms_find(w->space->atoms,bytes,size,&atom)==BEAM_ATOM_NOT_FOUND);
        } else {
            atom=result; done=1;
            CHECK(beam_atoms_count(w->space->atoms)==atoms+1);
        }
        beam_alloc_domain_begin_operation(domain); beam_process_destroy(p);
        if(!done) CHECK(domain->current==baseline);
    }
    CHECK(done && beam_atoms_find(peer->space->atoms,bytes,size,&atom)==BEAM_ATOM_NOT_FOUND);
    CHECK(beam_atoms_find(w->space->atoms,bytes,size,&atom)==BEAM_ATOM_OK);
    baseline=domain->current; atoms=beam_atoms_count(w->space->atoms);
    for(unsigned existing=0;existing<2;++existing) {
        uint64_t required=0;
        for(unsigned pass=0;pass<4;++pass) {
            p=create(w,module,existing?"existing":"from_list",NIL); p->reg[0]=characters(p,fresh,7,NIL);
            BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
            uint64_t credit=pass==0?budget->limit:pass==1?0:pass==2?required-1:required;
            budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget);
            Eterm result=existing?beam_bif_list_to_existing_atom_1(p,p->reg,NULL):beam_bif_list_to_atom_1(p,p->reg,NULL);
            if(!pass) { CHECK(result==atom); required=credit-budget->remaining; CHECK(required>1); }
            else if(pass==3) CHECK(result==atom && !budget->remaining);
            else CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL);
            beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
            beam_process_destroy(p); beam_work_budget_release(budget);
            CHECK(domain->current==baseline && beam_atoms_count(w->space->atoms)==atoms);
        }
    }
    /* Exhaust publication credit on a genuinely absent name: no atom may
     * appear merely because UTF-8 parsing succeeded. */
    fresh[6]=114; size=encode(fresh,7,bytes);
    p=create(w,module,"from_list",NIL); p->reg[0]=characters(p,fresh,7,NIL);
    BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
    budget->limit=budget->remaining=1+7+size;
    beam_work_domain_borrow(domain,budget);
    CHECK(is_non_value(beam_bif_list_to_atom_1(p,p->reg,NULL)) && p->status==BEAM_PROCESS_WORK_LIMIT);
    CHECK(beam_atoms_count(w->space->atoms)==atoms && beam_atoms_find(w->space->atoms,bytes,size,&atom)==BEAM_ATOM_NOT_FOUND);
    beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
    beam_process_destroy(p); beam_work_budget_release(budget); CHECK(domain->current==baseline);
}
int main(int argc,char **argv)
{
    FILE *file; CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    long length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)length);
    CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    BeamEngine *engine; BeamWorld *world,*peer; BeamCodeModule *module; BeamBeamError error;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&world)==BEAM_WORLD_OK);
    CHECK(beam_world_create(engine,&peer)==BEAM_WORLD_OK); beam_engine_enter(engine);
    BeamCodeStatus loaded=beam_code_load(world->space,bytes,(size_t)length,&module,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"load=%d stage=%s offset=%zu\n",loaded,error.stage,error.offset);
    CHECK(loaded==BEAM_CODE_OK); free(bytes);
    uint32_t nul[]={0},embedded[]={97,0,98},ascii[]={104,101,108,108,111};
    uint32_t lower[]={0x7f,0x80,0xff,0x100,0x7ff,0x800},upper[]={0xd7ff,0xe000,0xffff,0x10000,0x1f600,0x10ffff},maximum[255];
    for(size_t i=0;i<255;++i) maximum[i]=0x10ffff;
    vector(world,module,NULL,0); vector(world,module,nul,1); vector(world,module,embedded,3); vector(world,module,ascii,5);
    vector(world,module,lower,6); vector(world,module,upper,6); vector(world,module,maximum,255);
    uint32_t latin[]={0,127,128,255}; Eterm name=intern(world,latin,4);
    BeamProcess *p=create(world,module,"latin1",name); CHECK(run(p)==BEAM_PROCESS_DONE); BeamBitstringView view;
    unsigned char expected[]={0,127,128,255};
    CHECK(beam_bitstring_view(beam_process_result(p),&view) && !view.bit_offset && view.bit_size==32 && !memcmp(view.data,expected,4)); beam_process_destroy(p);
    uint32_t wide[]={256}; p=create(world,module,"latin1",intern(world,wide,1));
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
    for(unsigned kind=0;kind<6;++kind) {
        p=create(world,module,"convert",kind?make_small(0):NIL);
        Eterm *hp=p->htop;
        if(kind==2) { p->reg[0]=TUPLE1(hp,am_true); p->htop+=2; }
        else if(kind==3) { hp[0]=make_small(97); hp[1]=NIL; p->reg[0]=make_list(hp); p->htop+=2; }
        else if(kind==4) {
            double value=1.0; hp[0]=_make_header(1,FLOAT_SUBTAG); memcpy(hp+1,&value,sizeof(value));
            p->reg[0]=make_boxed(hp); p->htop+=2;
        } else if(kind==5) CHECK(beam_bitstring_build(world->space->domain,&p->off_heap,&p->htop,(const unsigned char *)"atom",32,0,&p->reg[0])==BEAM_ALLOC_OK);
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->exception_value==am_badarg); beam_process_destroy(p);
    }
    Eterm empty=intern(world,NULL,0);
    for(unsigned mode=0;mode<2;++mode) {
        p=create(world,module,"convert",empty); enter_bif(p); fill(p);
        BeamAllocDomain *domain=world->space->domain; size_t live=domain->current,limit=domain->limit;
        Prefix prefix={domain->system,0};
        if(mode) domain->system=(BeamSystemAllocator){&prefix,allocate,release}; else domain->limit=live;
        CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==NIL && !p->collections && domain->current==live);
        domain->system=prefix.backing; domain->limit=limit; beam_process_destroy(p);
    }
    failures(world,module,intern(world,upper,6),upper,6);
    failures(world,module,intern(world,maximum,255),maximum,255);
    list_atom_failures(world,peer,module);
    beam_engine_leave(engine); BeamReclamation *reclamation;
    CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK && beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK); beam_reclamation_release(reclamation); beam_world_release(world);
    CHECK(beam_world_stop(peer,&reclamation)==BEAM_WORLD_OK && beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK); beam_reclamation_release(reclamation); beam_world_release(peer);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_ATOM_LIST_OK unicode=true empty_nul=true max_name=true binary_regression=true moving_gc=true heap_credit=true allocation_work_prefixes=true list_parsing=true atom_publication_rollback=true namespace_isolation=true balanced=true"); return 0;
}
