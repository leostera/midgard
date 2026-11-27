/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#define _POSIX_C_SOURCE 200809L
#include "world_internal.h"
#include "process_internal.h"
#include "work_budget_internal.h"
#include "iolist_size.h"
#include "big.h"
#include "opcodes.h"
#include <stdio.h>
#include <time.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %d: %s\n",__LINE__,#x); exit(1); } } while(0)
typedef struct { size_t calls,fail,live,bytes; } Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t bytes)
{
    Memory *m=context; if(++m->calls==m->fail) return NULL;
    Header *h=malloc(sizeof(*h)+bytes); if(!h) return NULL;
    h->size=bytes; ++m->live; m->bytes+=bytes; return h+1;
}
static void release(void *context,void *pointer)
{
    Memory *m=context; Header *h=(Header *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size;
    memset(pointer,0xa5,h->size); free(h);
}
static BeamBytesView text(const char *s) { return (BeamBytesView){(const unsigned char *)s,strlen(s)}; }
static void tick(void) { struct timespec delay={0,1000000}; nanosleep(&delay,NULL); }
static void fused_collection(BeamWorld *world,Eterm module)
{
    Eterm function; BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_atoms_find(world->space->atoms,"repeat",6,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module,function,2,&entry)==BEAM_CODE_OK);
    unsigned char bytes[80]; memset(bytes,0x37,sizeof(bytes));
    Eterm args[2]={make_small(2),NIL};
    CHECK(beam_process_create(entry,args,2,128,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    CHECK(beam_bitstring_build(&world->domain,&p->off_heap,&p->htop,bytes,sizeof(bytes)*8,0,&p->reg[1])==BEAM_ALLOC_OK);
    BeamProcessStatus status=BEAM_PROCESS_READY; unsigned forced=0;
    for(unsigned step=0;step<1000 && status!=BEAM_PROCESS_DONE;++step) {
        int collect=p->i[0]==op_test_heap_1_put_list_Iy; size_t before=p->collections;
        if(collect) { while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL; ++forced; }
        status=beam_process_run(p,1,100);
        CHECK(status==BEAM_PROCESS_YIELDED || status==BEAM_PROCESS_DONE);
        if(collect) CHECK(p->collections==before+1);
    }
    CHECK(status==BEAM_PROCESS_DONE && forced==2);
    Eterm list=beam_process_result(p);
    for(unsigned i=0;i<2;++i) {
        CHECK(is_list(list)); BeamBitstringView view;
        CHECK(beam_bitstring_view(CAR(list_val(list)),&view) && view.bit_size==sizeof(bytes)*8 && !memcmp(view.data,bytes,sizeof(bytes)));
        list=CDR(list_val(list));
    }
    CHECK(is_nil(list)); beam_process_destroy(p);
}
static void components(BeamWorld *world,Memory *m)
{
    beam_engine_enter(world->engine);
    Eterm module,function; BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_atoms_find(world->space->atoms,"iolist_size_slice",17,&module)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(world->space->atoms,"identity",8,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(world->space,module,function,1,&entry)==BEAM_CODE_OK);
    unsigned char data[80]; memset(data,0x96,sizeof(data)); size_t baseline=m->live;
    for(unsigned offset=0;offset<8;++offset) for(unsigned tail=0;tail<8;++tail) {
        CHECK(beam_process_create_binary(entry,data,sizeof(data),128,&p)==BEAM_PROCESS_READY);
        BeamSubBits *view=(BeamSubBits *)boxed_val(p->reg[0]); CHECK(view->thing_word==BEAM_HEADER_SUB_BITS);
        view->start=offset; view->end=offset+65*8+tail;
        Eterm result=beam_bif_iolist_size_1(p,p->reg,NULL);
        if(tail) CHECK(is_non_value(result) && p->freason==BEAM_EXC_BADARG);
        else {
            CHECK(result==make_small(65)); Eterm binary=p->reg[0];
            Eterm list=CONS(p->htop,binary,binary); p->htop+=2;
            p->reg[0]=CONS(p->htop,make_small(255),list); p->htop+=2;
            CHECK(beam_bif_iolist_size_1(p,p->reg,NULL)==make_small(131));
        }
        beam_process_destroy(p); CHECK(m->live==baseline);
    }
    CHECK(beam_process_create_binary(entry,data,sizeof(data),2048,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    Eterm binary=p->reg[0]; size_t calls=m->calls; m->fail=calls+1;
    CHECK(beam_bif_iolist_size_1(p,p->reg,NULL)==make_small(sizeof(data)));
    p->reg[0]=NIL; CHECK(beam_bif_iolist_size_1(p,p->reg,NULL)==make_small(0));
    p->reg[0]=make_small(3); CHECK(is_non_value(beam_bif_iolist_size_1(p,p->reg,NULL)) && p->freason==BEAM_EXC_BADARG);
    CHECK(m->calls==calls); m->fail=0; p->freason=BEAM_EXC_NULL;
    p->reg[0]=binary;
    for(unsigned i=0;i<512;++i) { p->reg[0]=CONS(p->htop,p->reg[0],NIL); p->htop+=2; }
    p->heap_reserved=7; Eterm root=p->reg[0]; Eterm *heap=p->heap; size_t live=m->live,bytes=m->bytes;
    BeamAllocDomain *domain=&world->domain; size_t prefixes=0;
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<20); size_t before=m->calls; m->fail=before+prefix;
        p->status=BEAM_PROCESS_READY; beam_alloc_domain_begin_operation(domain);
        Eterm result=beam_bif_iolist_size_1(p,p->reg,NULL); m->fail=0;
        if(is_non_value(result)) CHECK(p->status==BEAM_PROCESS_NO_MEMORY && p->freason==BEAM_EXC_NULL);
        else CHECK(result==make_small(sizeof(data)));
        CHECK(m->live==live && m->bytes==bytes && p->heap==heap && p->reg[0]==root && !p->collections && p->heap_reserved==7);
        ++prefixes; if(!is_non_value(result) && prefix>m->calls-before) break;
    }
    beam_alloc_domain_begin_operation(domain); p->status=BEAM_PROCESS_READY;
    size_t limit=domain->limit; domain->limit=domain->current;
    CHECK(is_non_value(beam_bif_iolist_size_1(p,p->reg,NULL)) && p->status==BEAM_PROCESS_LIMIT && p->freason==BEAM_EXC_NULL);
    CHECK(m->live==live && m->bytes==bytes); domain->limit=limit; beam_alloc_domain_begin_operation(domain);
    uint64_t cost=0;
    for(unsigned mode=0;mode<4;++mode) {
        BeamWorkBudget *budget=beam_work_budget_create(world); CHECK(budget);
        uint64_t credit=mode==0?1000000:mode==1?cost:mode==2?cost-1:0;
        budget->limit=budget->remaining=credit; p->status=BEAM_PROCESS_READY;
        beam_work_domain_borrow(domain,budget); Eterm result=beam_bif_iolist_size_1(p,p->reg,NULL);
        if(mode<2) {
            CHECK(result==make_small(sizeof(data)));
            if(!mode) { cost=credit-budget->remaining; CHECK(cost>1); } else CHECK(!budget->remaining);
        } else CHECK(is_non_value(result) && p->status==BEAM_PROCESS_WORK_LIMIT && p->freason==BEAM_EXC_NULL);
        beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain); beam_alloc_domain_begin_operation(domain);
        beam_work_budget_release(budget);
        CHECK(m->live==live && m->bytes==bytes && p->heap==heap && p->reg[0]==root && !p->collections);
    }
    /* Arithmetic boundary witnesses without pretending to allocate enormous
     * binaries or execute billions of guest list visits. */
    BeamIolistSize size={UINTPTR_MAX,0}; CHECK(beam_iolist_size_add(&size,1) && !size.low && size.high==1);
    BeamIolistSize overflow={UINTPTR_MAX,UINTPTR_MAX}; CHECK(!beam_iolist_size_add(&overflow,1) && overflow.low==UINTPTR_MAX && overflow.high==UINTPTR_MAX);
    CHECK(beam_iolist_size_result(p,(BeamIolistSize){MAX_SMALL,0})==make_small(MAX_SMALL));
    p->status=BEAM_PROCESS_READY;
    while(p->htop<p->stop-S_RESERVED) *p->htop++=NIL;
    Eterm result=beam_iolist_size_result(p,(BeamIolistSize){(Uint)MAX_SMALL+1,0});
    CHECK(beam_is_big(result) && beam_big_size(result)==1 && boxed_val(result)[1]==(Uint)MAX_SMALL+1 && p->collections && p->heap!=heap);
    CHECK(beam_bif_iolist_size_1(p,p->reg,NULL)==make_small(sizeof(data)) && p->heap_reserved==7);
    result=beam_iolist_size_result(p,size); CHECK(beam_is_big(result) && beam_big_size(result)==2 && !boxed_val(result)[1] && boxed_val(result)[2]==1);
    beam_process_destroy(p); fused_collection(world,module); beam_engine_leave(world->engine);
    printf("CORE_IOLIST_SIZE_OK offsets=8 tails=8 allocation_prefixes=%zu exact_credit=true one_below=true zero=true memory_limit=true borrowed_roots_stable=true moving_result=true wide_counter=true\n",prefixes);
}
int main(int argc,char **argv)
{
    FILE *file; CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    long length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)length);
    CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    Memory memory={0}; BeamSystemAllocator allocator={&memory,allocate,release}; BeamEngine *engine; BeamWorld *world;
    CHECK(beam_engine_create(&allocator,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&world)==BEAM_WORLD_OK);
    BeamWorldLoadReport report={0}; BeamWorldStatus status=beam_world_load_report(world,(BeamBytesView){bytes,(size_t)length},&report);
    if(status!=BEAM_WORLD_OK) fprintf(stderr,"load=%d stage=%s offset=%zu\n",status,report.stage?report.stage:"",report.offset);
    CHECK(status==BEAM_WORLD_OK); free(bytes); components(world,&memory);
    BeamCall *call; BeamBytesView result;
    CHECK(beam_world_start(world,text("iolist_size_slice"),text("cases"),text("size"),&call)==BEAM_WORLD_OK);
    for(size_t i=0;i<10000 && (status=beam_call_poll(call,&result))==BEAM_WORLD_PENDING;++i) tick();
    if(status!=BEAM_WORLD_OK) fprintf(stderr,"execution=%d\n",status);
    CHECK(status==BEAM_WORLD_OK && result.size==4 && !memcmp(result.data,"size",4));
    CHECK(beam_call_consume(call)==BEAM_WORLD_OK); beam_call_release(call);
    BeamReclamation *reclamation; CHECK(beam_world_stop(world,&reclamation)==BEAM_WORLD_OK);
    for(size_t i=0;i<10000 && beam_reclamation_poll(reclamation)==BEAM_WORLD_PENDING;++i) tick();
    CHECK(beam_reclamation_consume(reclamation)==BEAM_WORLD_OK); beam_reclamation_release(reclamation); beam_world_release(world);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!memory.live && !memory.bytes);
}
