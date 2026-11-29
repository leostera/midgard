/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "big.h"
#include "flatmap.h"
#include "binary.h"
#include "writable.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef enum { SMALL, POSITIVE_BIG, NEGATIVE_BIG, FLOAT, ATOM, FALSE_ATOM, OTHER_ATOM, EMPTY_LIST, LIST, IMPROPER_LIST, TUPLE, MAP, BINARY, EMPTY_BINARY, REF_BINARY, PARTIAL_BITS, OFFSET_BINARY, OFFSET_BITS, KIND_COUNT } Kind;
typedef enum { INTEGER_PREDICATE, LIST_PREDICATE, ATOM_PREDICATE, BINARY_PREDICATE } Predicate;
static Predicate predicate;
static const char *predicate_name(void)
{ return predicate==INTEGER_PREDICATE?"integer":predicate==LIST_PREDICATE?"list":predicate==ATOM_PREDICATE?"atom":"binary"; }
static int accepts(Kind kind)
{
    if(predicate==INTEGER_PREDICATE) return kind<=NEGATIVE_BIG;
    if(predicate==LIST_PREDICATE) return kind==EMPTY_LIST || kind==LIST || kind==IMPROPER_LIST;
    if(predicate==ATOM_PREDICATE) return kind==ATOM || kind==FALSE_ATOM || kind==OTHER_ATOM;
    return kind==BINARY || kind==EMPTY_BINARY || kind==REF_BINARY || kind==OFFSET_BINARY;
}
static Kind positive_kind(void) { return predicate==INTEGER_PREDICATE?POSITIVE_BIG:predicate==LIST_PREDICATE?LIST:predicate==ATOM_PREDICATE?ATOM:BINARY; }
static Kind second_kind(void) { return predicate==INTEGER_PREDICATE?NEGATIVE_BIG:predicate==LIST_PREDICATE?IMPROPER_LIST:predicate==ATOM_PREDICATE?OTHER_ATOM:OFFSET_BINARY; }
static Eterm atom(BeamWorld *w,const char *name)
{ Eterm value; CHECK(beam_atoms_find(w->space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value; }
static BeamProcess *create(BeamWorld *w,BeamCodeModule *module,const char *name,Kind kind)
{
    BeamCodeEntry *entry; BeamProcess *p; Eterm args[]={make_small(-5),am_true};
    size_t arity=!strcmp(name,"guard_y")?2:1;
    CHECK(beam_code_entry_acquire(w->space,module->name,atom(w,name),arity,&entry)==BEAM_CODE_OK);
    {
        CHECK(beam_process_create(entry,args,arity,512,&p)==BEAM_PROCESS_READY);
        Eterm *hp=p->htop;
        switch(kind) {
        case BINARY:case EMPTY_BINARY:case REF_BINARY:case PARTIAL_BITS:case OFFSET_BINARY:case OFFSET_BITS: {
            unsigned char data[100]; memset(data,0xa5,sizeof(data));
            size_t bits=kind==EMPTY_BINARY?0:kind==BINARY?32:kind==PARTIAL_BITS?7:800;
            CHECK(beam_bitstring_build(w->space->domain,&p->off_heap,&p->htop,data,bits,0,&p->reg[0])==BEAM_ALLOC_OK);
            if(kind==OFFSET_BINARY || kind==OFFSET_BITS) {
                BeamSubBits *sub=(BeamSubBits *)boxed_val(p->reg[0]); sub->start=3; sub->end=kind==OFFSET_BINARY?11:10;
            }
            break;
        }
        case SMALL: break;
        case POSITIVE_BIG:case NEGATIVE_BIG:
            hp[0]=_make_header(2,kind==POSITIVE_BIG?POS_BIG_SUBTAG:NEG_BIG_SUBTAG);
            hp[1]=0; hp[2]=1; p->reg[0]=make_boxed(hp); p->htop+=3; break;
        case FLOAT: {
            double value=1.0; hp[0]=_make_header(1,FLOAT_SUBTAG); memcpy(hp+1,&value,sizeof(value));
            p->reg[0]=make_boxed(hp); p->htop+=2; break;
        }
        case ATOM:p->reg[0]=am_true; break;
        case FALSE_ATOM:p->reg[0]=am_false; break;
        case OTHER_ATOM:p->reg[0]=atom(w,"no"); break;
        case EMPTY_LIST:p->reg[0]=NIL; break;
        case LIST:case IMPROPER_LIST:
            hp[0]=make_small(1); hp[1]=kind==LIST?NIL:am_true; p->reg[0]=make_list(hp); p->htop+=2; break;
        case TUPLE:p->reg[0]=TUPLE1(hp,make_small(1)); p->htop+=2; break;
        case MAP:
            hp[0]=BEAM_FLATMAP_HEADER; hp[1]=0; hp[3]=make_arityval_zero(); hp[2]=make_tuple(hp+3);
            p->reg[0]=make_boxed(hp); p->htop+=4; break;
        default:CHECK(0);
        }
    }
    beam_code_entry_release(entry); return p;
}
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus status=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i) status=beam_process_run(p,1,100);
    return status;
}
static void result(BeamWorld *w,BeamProcess *p,const char *name,Kind kind)
{
    int accepted=accepts(kind); Eterm value=beam_process_result(p);
    if(!strcmp(name,"check")) CHECK(value==(accepted?am_true:am_false));
    else if(!strcmp(name,"guard_y")) CHECK(value==(accepted?am_true:atom(w,"no")));
    else if(!strcmp(name,"allocate_guard") && accepted) {
        CHECK(is_tuple(value) && arityval(*tuple_val(value))==2 && tuple_val(value)[1]==atom(w,predicate_name()));
        Eterm payload=tuple_val(value)[2];
        if(kind>=BINARY) {
            BeamBitstringView view; CHECK(beam_bitstring_view(payload,&view));
            CHECK(view.bit_size==(kind==EMPTY_BINARY?0:kind==BINARY?32:kind==REF_BINARY?800:8));
            CHECK(view.bit_offset==(kind==OFFSET_BINARY?3:0));
        }
        else if(kind==ATOM || kind==FALSE_ATOM || kind==OTHER_ATOM) CHECK(payload==(kind==ATOM?am_true:kind==FALSE_ATOM?am_false:atom(w,"no")));
        else if(kind==EMPTY_LIST) CHECK(payload==NIL);
        else if(kind==LIST || kind==IMPROPER_LIST) CHECK(is_list(payload) && list_val(payload)[0]==make_small(1) && list_val(payload)[1]==(kind==LIST?NIL:am_true));
        else if(kind==SMALL) CHECK(payload==make_small(-5));
        else CHECK(beam_is_big(payload) && beam_big_size(payload)==2 && boxed_val(payload)[1]==0 && boxed_val(payload)[2]==1 &&
                   (*boxed_val(payload)&_TAG_HEADER_MASK)==(kind==POSITIVE_BIG?POS_BIG_SUBTAG:NEG_BIG_SUBTAG));
    } else CHECK(value==atom(w,accepted?"yes":"no"));
}
static void fill(BeamProcess *p) { while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL; }
static void *deny(void *context,size_t bytes) { (void)context; (void)bytes; return NULL; }
typedef struct { BeamSystemAllocator backing; size_t remaining; } Prefix;
static void *prefix_allocate(void *context,size_t bytes)
{
    Prefix *p=context; if(!p->remaining) return NULL;
    --p->remaining; return p->backing.allocate(p->backing.context,bytes);
}
static void prefix_release(void *context,void *ptr)
{ Prefix *p=context; p->backing.release(p->backing.context,ptr); }
static void gc_prefixes(BeamWorld *w,BeamCodeModule *module)
{
    BeamAllocDomain *domain=w->space->domain; size_t baseline=domain->current; int done=0;
    for(size_t allowance=0;allowance<20 && !done;++allowance) {
        BeamProcess *p=create(w,module,"allocate_guard",positive_kind());
        if(predicate==INTEGER_PREDICATE) CHECK(p->i[0]==op_is_integer_allocate_fxtt);
        else {
            CHECK(p->i[0]==(predicate==LIST_PREDICATE?op_is_list_fx:predicate==ATOM_PREDICATE?op_is_atom_fx:op_is_binary_fx));
            CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
            CHECK(p->i[0]==op_allocate_tt || p->i[0]==op_i_allocate_zero_tt);
        }
        fill(p);
        size_t live=domain->current; Eterm *old_heap=p->htop;
        Prefix prefix={domain->system,allowance}; domain->system=(BeamSystemAllocator){&prefix,prefix_allocate,prefix_release};
        BeamProcessStatus status=run(p); domain->system=prefix.backing;
        if(status==BEAM_PROCESS_DONE) {
            CHECK(allowance>0 && p->collections>0); result(w,p,"allocate_guard",positive_kind()); done=1;
        } else CHECK(status==BEAM_PROCESS_NO_MEMORY && !p->collections && p->htop==old_heap && domain->current==live);
        beam_alloc_domain_begin_operation(domain); beam_process_destroy(p); CHECK(domain->current==baseline);
    }
    CHECK(done);
}
static void boundaries(BeamWorld *w,BeamCodeModule *module)
{
    BeamAllocDomain *domain=w->space->domain; size_t baseline=domain->current;
    BeamProcess *rejected=create(w,module,"allocate_guard",FLOAT); fill(rejected);
    size_t limit=domain->limit; BeamSystemAllocator system=domain->system;
    domain->limit=domain->current; domain->system.allocate=deny;
    CHECK(run(rejected)==BEAM_PROCESS_DONE && !rejected->collections);
    domain->limit=limit; domain->system=system;
    result(w,rejected,"allocate_guard",FLOAT); beam_process_destroy(rejected); CHECK(domain->current==baseline);
    const char *names[]={"check","guarded","guard_y","allocate_guard"};
    for(size_t n=0;n<4;++n) for(unsigned gc=0;gc<2;++gc) {
        if(gc && n!=3) continue;
        for(unsigned mode=0;mode<3;++mode) {
            BeamProcess *p=create(w,module,names[n],positive_kind()); if(gc) fill(p);
            size_t live=domain->current,limit=domain->limit; BeamSystemAllocator system=domain->system;
            if(mode==1) domain->limit=live; if(mode==2) domain->system.allocate=deny;
            BeamProcessStatus status=run(p); domain->limit=limit; domain->system=system;
            if(gc && mode) CHECK(status==(mode==1?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY));
            else { CHECK(status==BEAM_PROCESS_DONE); result(w,p,names[n],positive_kind()); if(gc) CHECK(p->collections>0); }
            beam_alloc_domain_begin_operation(domain); beam_process_destroy(p); CHECK(domain->current==baseline);
        }
        const Kind work_kinds[]={second_kind(),FLOAT,EMPTY_LIST,PARTIAL_BITS};
        for(size_t k=0;k<sizeof(work_kinds)/sizeof(*work_kinds);++k) {
            uint64_t required=0;
            for(uint64_t pass=0;pass<=required+1;++pass) {
                BeamProcess *p=create(w,module,names[n],work_kinds[k]); if(gc) fill(p);
                BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); uint64_t credit=pass?pass-1:1000000;
                budget->limit=budget->remaining=credit; beam_work_domain_borrow(domain,budget);
                BeamProcessStatus status=run(p);
                if(!pass) { CHECK(status==BEAM_PROCESS_DONE); required=credit-budget->remaining; CHECK(required>1 && required<10000); }
                else if(credit==required) CHECK(status==BEAM_PROCESS_DONE && budget->remaining==0);
                else CHECK(status==BEAM_PROCESS_WORK_LIMIT);
                if(status==BEAM_PROCESS_DONE) result(w,p,names[n],work_kinds[k]);
                beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
                beam_process_destroy(p); beam_work_budget_release(budget); CHECK(domain->current==baseline);
            }
        }
    }
}
static void binary_metadata(BeamWorld *w,BeamCodeModule *module)
{
    const char *names[]={"check","guarded","guard_y"};
    for(size_t n=0;n<3;++n) for(unsigned writable=0;writable<2;++writable) {
        BeamProcess *p=create(w,module,names[n],writable?SMALL:OFFSET_BINARY);
        if(writable) CHECK(beam_writable_init(p,100,&p->reg[0])==BEAM_WRITABLE_OK);
        BeamSubBits *sub=(BeamSubBits *)boxed_val(p->reg[0]);
        if(!writable) sub->base_flags|=BEAM_SUB_VOLATILE;
        BeamSubBits before=*sub; BeamBinRef *ref=(BeamBinRef *)boxed_val(sub->orig);
        Uint flags=ref->val->intern.flags,refs=atomic_load(&ref->val->intern.refc);
        CHECK(run(p)==BEAM_PROCESS_DONE && !p->collections);
        CHECK(beam_process_result(p)==(n==1?atom(w,"yes"):am_true));
        CHECK(!memcmp(sub,&before,sizeof(before)) && ref->val->intern.flags==flags && atomic_load(&ref->val->intern.refc)==refs);
        beam_process_destroy(p);
    }
}
static void literal_guards(BeamWorld *w,const char *path)
{
    FILE *file=fopen(path,"rb"); CHECK(file && !fseek(file,0,SEEK_END));
    long length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)length); CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    BeamCodeModule *module; BeamBeamError error;
    BeamCodeStatus status=beam_code_load(w->space,bytes,(size_t)length,&module,&error); free(bytes);
    CHECK(status==BEAM_CODE_OK);
    const char *names[]={predicate_name(),predicate==INTEGER_PREDICATE?"noninteger":predicate==LIST_PREDICATE?"nonlist":predicate==ATOM_PREDICATE?"nonatom":"nonbinary"};
    for(size_t i=0;i<2;++i) {
        BeamProcess *p=create(w,module,names[i],SMALL);
        CHECK(run(p)==BEAM_PROCESS_DONE && beam_process_result(p)==atom(w,i?"no":"yes")); beam_process_destroy(p);
    }
}
int main(int argc,char **argv)
{
    CHECK(argc==3 || (argc==4 && (!strcmp(argv[3],"list") || !strcmp(argv[3],"atom") || !strcmp(argv[3],"binary"))));
    predicate=argc==3?INTEGER_PREDICATE:!strcmp(argv[3],"list")?LIST_PREDICATE:!strcmp(argv[3],"atom")?ATOM_PREDICATE:BINARY_PREDICATE;
    FILE *file; long length; CHECK((file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)length);
    CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    BeamEngine *engine; BeamWorld *world; BeamCodeModule *module; BeamBeamError error;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&world)==BEAM_WORLD_OK); beam_engine_enter(engine);
    BeamCodeStatus loaded=beam_code_load(world->space,bytes,(size_t)length,&module,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"load=%d stage=%s offset=%zu\n",loaded,error.stage,error.offset);
    CHECK(loaded==BEAM_CODE_OK); free(bytes);
    literal_guards(world,argv[2]);
    const char *names[]={"check","guarded","allocate_guard","guard_y"};
    for(size_t n=0;n<4;++n) for(Kind kind=SMALL;kind<KIND_COUNT;++kind) {
        BeamProcess *p=create(world,module,names[n],kind); CHECK(run(p)==BEAM_PROCESS_DONE); result(world,p,names[n],kind); beam_process_destroy(p);
    }
    BeamProcess *other=create(world,module,"other_types",SMALL);
    CHECK(run(other)==BEAM_PROCESS_DONE && is_tuple(beam_process_result(other)));
    Eterm *values=tuple_val(beam_process_result(other)); CHECK(arityval(values[0])==4);
    for(size_t i=1;i<=4;++i) CHECK(values[i]==am_false);
    beam_process_destroy(other);
    if(predicate==BINARY_PREDICATE) binary_metadata(world,module);
    gc_prefixes(world,module); boundaries(world,module); beam_engine_leave(engine); BeamReclamation *reclamation;
    CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK && beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK); beam_reclamation_release(reclamation); beam_world_release(world);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    printf("CORE_TYPE_PREDICATE_OK predicate=%s body=true guards=true true_false_types=true moving_gc=true memory_oom=true gc_allocation_prefixes=true literal_guards=true work_prefixes=true balanced=true\n",predicate_name());
    return 0;
}
