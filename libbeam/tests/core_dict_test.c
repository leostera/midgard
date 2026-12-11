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
typedef enum { FRESH, COLLIDE, REPLACE, IMMEDIATE, ERASE, GET, MISSING } Operation;
static BeamProcess *create(BeamWorld *w,BeamCodeModule *m)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p; unsigned char input[100]; memset(input,0x7b,sizeof(input));
    CHECK(beam_atoms_find(w->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,m->name,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create_binary(entry,input,sizeof(input),1024,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); CHECK(!p->dictionary); return p;
}
static Eterm get(BeamProcess *p,Sint key)
{ p->reg[0]=make_small(key); return beam_bif_get_1(p,p->reg,NULL); }
static Eterm put(BeamProcess *p,Sint key,Eterm value)
{ p->reg[0]=make_small(key); p->reg[1]=value; return beam_bif_put_2(p,p->reg,NULL); }
static Eterm erase(BeamProcess *p,Sint key)
{ p->reg[0]=make_small(key); return beam_bif_erase_1(p,p->reg,NULL); }
static void binary(Eterm term)
{ BeamBitstringView view; CHECK(beam_bitstring_view(term,&view) && view.bit_size==800 && view.data[0]==0x7b && view.data[99]==0x7b); }
static void prepare(BeamProcess *p,Operation op)
{
    Eterm input=p->reg[0];
    if(op!=FRESH) { CHECK(put(p,1,input)==am_undefined); CHECK(put(p,9,make_small(9))==am_undefined); }
    p->reg[0]=make_small(op==FRESH?1:op==COLLIDE?17:op==MISSING?99:9);
    p->reg[1]=op==IMMEDIATE?am_ok:input;
    p->heap_reserved=13;
    while(p->htop<p->stop-S_RESERVED-p->heap_reserved) *p->htop++=NIL;
}
static Eterm operation(BeamProcess *p,Operation op)
{
    if(op==ERASE) return beam_bif_erase_1(p,p->reg,NULL);
    if(op==GET || op==MISSING) return beam_bif_get_1(p,p->reg,NULL);
    return beam_bif_put_2(p,p->reg,NULL);
}
static void state(BeamProcess *p,Operation op,int success)
{
    CHECK(p->heap_reserved==13);
    if(op==FRESH && !success) { CHECK(!p->dictionary); return; }
    CHECK(p->dictionary && p->dictionary->numElements==(op==FRESH?1:success && op==COLLIDE?3:success && op==ERASE?1:2));
    binary(get(p,1));
    if(op==FRESH) return;
    Eterm nine=get(p,9);
    if(success && op==REPLACE) binary(nine);
    else CHECK(nine==(success && op==IMMEDIATE?am_ok:success && op==ERASE?am_undefined:make_small(9)));
    if(success && op==COLLIDE) binary(get(p,17));
}
typedef struct { BeamSystemAllocator backing; size_t remaining; } Prefix;
static void *allocate(void *ctx,size_t size)
{ Prefix *p=ctx; if(!p->remaining) return NULL; --p->remaining; return p->backing.allocate(p->backing.context,size); }
static void release(void *ctx,void *ptr) { Prefix *p=ctx; p->backing.release(p->backing.context,ptr); }
static void prefixes(BeamWorld *w,BeamCodeModule *m,Operation op)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current,blocks=d->block_count; int complete=0;
    for(size_t prefix=0;prefix<20 && !complete;++prefix) {
        BeamProcess *p=create(w,m); prepare(p,op); Prefix fault={d->system,prefix?prefix-1:0}; size_t limit=d->limit;
        if(prefix) d->system=(BeamSystemAllocator){&fault,allocate,release}; else d->limit=d->current;
        Eterm result=operation(p,op); complete=!is_non_value(result);
        d->system=fault.backing; d->limit=limit;
        if(!complete) CHECK(p->status==(prefix?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT));
        else CHECK(result==(op==FRESH || op==COLLIDE || op==MISSING?am_undefined:make_small(9)));
        beam_alloc_domain_begin_operation(d); p->status=BEAM_PROCESS_READY; state(p,op,complete); beam_process_destroy(p);
        CHECK(d->current==baseline && d->block_count==blocks);
    }
    CHECK(complete);
    uint64_t required=0;
    for(uint64_t pass=0;pass<=required+1;++pass) {
        BeamProcess *p=create(w,m); prepare(p,op); BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget);
        uint64_t credit=pass?pass-1:1000000; budget->remaining=budget->limit=credit; beam_work_domain_borrow(d,budget);
        Eterm result=operation(p,op); int success=!is_non_value(result);
        if(!pass) { CHECK(success); required=credit-budget->remaining; CHECK(required>0 && required<100000); }
        else if(credit<required) CHECK(!success && p->status==BEAM_PROCESS_WORK_LIMIT);
        else CHECK(success && !budget->remaining);
        beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d); p->status=BEAM_PROCESS_READY;
        state(p,op,success); beam_process_destroy(p); beam_work_budget_release(budget);
        CHECK(d->current==baseline && d->block_count==blocks);
    }
}
static void roots(BeamWorld *w,BeamCodeModule *m)
{
    BeamProcess *p=create(w,m),*peer=create(w,m); Eterm input=p->reg[0];
    CHECK(put(p,1,input)==am_undefined && get(peer,1)==am_undefined);
    CHECK(put(p,9,make_small(9))==am_undefined && put(p,17,am_ok)==am_undefined);
    for(unsigned i=0;i<MAX_REG;++i) p->reg[i]=NIL;
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY); binary(get(p,1));
    p->reg[1]=get(p,1); CHECK(beam_process_has_other_reference(p,p->reg[1],&p->reg[1]));
    CHECK(erase(p,9)==make_small(9)); binary(erase(p,1));
    CHECK(is_tuple(p->dictionary->data[1]) && erase(p,17)==am_ok && !p->dictionary->numElements && is_nil(p->dictionary->data[1]));
    CHECK(put(p,-1,am_undefined)==am_undefined && p->dictionary->numElements==1 && erase(p,-1)==am_undefined && !p->dictionary->numElements);
    p->reg[0]=am_ok; p->reg[1]=am_true; CHECK(beam_bif_put_2(p,p->reg,NULL)==am_undefined && beam_bif_get_1(p,p->reg,NULL)==am_true);
    /* General Erlang term keys: NIL, pid, binary, and structurally-equal heap tuples across GC. */
    p->reg[0]=NIL; p->reg[1]=make_small(10);
    CHECK(beam_bif_put_2(p,p->reg,NULL)==am_undefined && beam_bif_get_1(p,p->reg,NULL)==make_small(10));
    CHECK(beam_bif_erase_1(p,p->reg,NULL)==make_small(10) && beam_bif_get_1(p,p->reg,NULL)==am_undefined);
    Eterm pid=((Uint)7<<_TAG_IMMED1_SIZE)|_TAG_IMMED1_PID;
    Eterm *t1=p->htop; Eterm key1=TUPLE2(t1,am_ok,pid); p->htop+=3;
    p->reg[0]=key1; p->reg[1]=make_small(77);
    CHECK(beam_bif_put_2(p,p->reg,NULL)==am_undefined);
    for(unsigned i=0;i<MAX_REG;++i) p->reg[i]=NIL;
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY);
    Eterm *t2=p->htop; Eterm key2=TUPLE2(t2,am_ok,pid); p->htop+=3;
    p->reg[0]=key2; CHECK(beam_bif_get_1(p,p->reg,NULL)==make_small(77));
    p->reg[0]=key2; p->reg[1]=make_small(88);
    CHECK(beam_bif_put_2(p,p->reg,NULL)==make_small(77) && beam_bif_get_1(p,p->reg,NULL)==make_small(88));
    p->reg[0]=key2; CHECK(beam_bif_erase_1(p,p->reg,NULL)==make_small(88) && beam_bif_get_1(p,p->reg,NULL)==am_undefined);
    /* PID key. */
    p->reg[0]=pid; p->reg[1]=am_false;
    CHECK(beam_bif_put_2(p,p->reg,NULL)==am_undefined && beam_bif_get_1(p,p->reg,NULL)==am_false);
    CHECK(beam_bif_erase_1(p,p->reg,NULL)==am_false);
    /* Exact equality: 1 and 1.0 are distinct keys. */
    CHECK(put(p,1,am_true)==am_undefined);
    Eterm *fp=p->htop; fp[0]=_make_header(1,FLOAT_SUBTAG); fp[1]=UINT64_C(0x3ff0000000000000); p->htop+=2;
    p->reg[0]=make_boxed(fp); p->reg[1]=am_false;
    CHECK(beam_bif_put_2(p,p->reg,NULL)==am_undefined && beam_bif_get_1(p,p->reg,NULL)==am_false);
    p->reg[2]=p->reg[0];
    CHECK(get(p,1)==am_true);
    p->reg[0]=p->reg[2]; CHECK(beam_bif_erase_1(p,p->reg,NULL)==am_false && erase(p,1)==am_true);
    p->reg[2]=NIL;
    /* Put a heap tuple key when the heap is full so GC runs mid-put and moves key in reg[0]. */
    Eterm *t3=p->htop; Eterm key3=TUPLE2(t3,am_ok,make_small(123)); p->htop+=3;
    Eterm *v3=p->htop; Eterm val3=TUPLE2(v3,am_true,make_small(456)); p->htop+=3;
    p->reg[0]=key3; p->reg[1]=val3;
    while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
    size_t collections_before=p->collections;
    CHECK(beam_bif_put_2(p,p->reg,NULL)==am_undefined && p->collections>collections_before);
    Eterm *t4=p->htop; Eterm key4=TUPLE2(t4,am_ok,make_small(123)); p->htop+=3;
    p->reg[0]=key4; Eterm got=beam_bif_get_1(p,p->reg,NULL);
    CHECK(is_tuple(got) && tuple_val(got)[1]==am_true && tuple_val(got)[2]==make_small(456));
    p->reg[0]=key4; Eterm erased=beam_bif_erase_1(p,p->reg,NULL); CHECK(is_tuple(erased));
    beam_process_destroy(peer); beam_process_destroy(p);
}
static BeamCodeModule *load(BeamWorld *w,const char *path)
{
    FILE *f=fopen(path,"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamCodeModule *m; BeamBeamError error; CHECK(beam_code_load(w->space,bytes,(size_t)size,&m,&error)==BEAM_CODE_OK); free(bytes); return m;
}
static void locations(BeamWorld *w,BeamCodeModule *m)
{
    const char *names[]={"query","query_y"};
    for(unsigned i=0;i<2;++i) {
        Eterm name,key=make_small(9); BeamCodeEntry *entry; BeamProcess *p;
        CHECK(beam_atoms_find(w->space->atoms,names[i],strlen(names[i]),&name)==BEAM_ATOM_OK);
        CHECK(beam_code_entry_acquire(w->space,m->name,name,1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&key,1,512,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
        CHECK(put(p,9,make_small(42))==am_undefined);
        BeamProcessStatus status=BEAM_PROCESS_READY;
        for(unsigned j=0;j<100 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++j) status=beam_process_run(p,1,100);
        CHECK(status==BEAM_PROCESS_DONE && beam_process_result(p)==make_small(42)); beam_process_destroy(p);
    }
}
static void code_roots(BeamWorld *w,BeamCodeModule *host,BeamCodeModule *target)
{
    BeamProcess *p=create(w,host); Eterm name; Uint cost=0;
    CHECK(beam_atoms_find(w->space->atoms,"one",3,&name)==BEAM_ATOM_OK);
    Export *entry=beam_export_find(w->space,target->name,name,1); CHECK(entry);
    CHECK(beam_fun_retain_export(w->space,&p->fun_leases,entry,&cost)==BEAM_ALLOC_OK);
    BeamFun *fun=(BeamFun *)p->htop; fun->thing_word=BEAM_FUN_HEADER(1,0)|((Uint)1<<BEAM_FUN_KIND_SHIFT); fun->entry.exp=entry; p->htop+=BEAM_FUN_WORDS;
    CHECK(put(p,1,make_boxed((Eterm *)fun))==am_undefined);
    for(unsigned i=0;i<MAX_REG;++i) p->reg[i]=NIL;
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && beam_code_unload(target)==BEAM_CODE_BUSY);
    CHECK(beam_fun(get(p,1))->entry.exp==entry);
    CHECK(beam_fun(erase(p,1))!=NULL); /* Discard returned fun before the next GC. */
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && !p->fun_leases && beam_code_unload(target)==BEAM_CODE_OK);
    beam_process_destroy(p);
}
int main(int argc,char **argv)
{
    CHECK(argc==4); FILE *f=fopen(argv[1],"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)size); CHECK(bytes && fread(bytes,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK);
    beam_engine_enter(engine); BeamCodeModule *m; BeamBeamError error; BeamCodeStatus loaded=beam_code_load(w->space,bytes,(size_t)size,&m,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"dict load=%d stage=%s\n",loaded,error.stage?error.stage:"unknown"); CHECK(loaded==BEAM_CODE_OK); free(bytes);
    BeamCodeModule *location_module=load(w,argv[2]),*target=load(w,argv[3]);
    locations(w,location_module); code_roots(w,m,target);
    size_t baseline=w->space->domain->current; roots(w,m);
    for(Operation op=FRESH;op<=MISSING;++op) prefixes(w,m,op);
    CHECK(w->space->domain->current==baseline); beam_engine_leave(engine);
    BeamReclamation *r; CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(w);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_DICT_OK native_buckets=true collisions=true put_get_erase=true gc_roots=true peer_empty=true undefined_value=true key_refusal=true allocation_work_prefixes=true mutation_atomic=true balanced=true"); return 0;
}
