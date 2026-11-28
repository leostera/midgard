/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "executor.h"
#include "writable.h"
#include <stdio.h>
#include <time.h>
/* Allocations on the host thread, as opposed to an Engine worker. */
static _Thread_local int on_host_thread;
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct { size_t calls,fail,live,bytes; _Atomic size_t worker_allocations; _Atomic int fail_worker; } Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t bytes)
{
    Memory *m=context;
    if(!on_host_thread) {
        atomic_fetch_add(&m->worker_allocations,1);
        if(atomic_exchange(&m->fail_worker,0)) return NULL;
    }
    if(++m->calls==m->fail) return NULL;
    Header *h=malloc(sizeof(*h)+bytes); if(!h) return NULL;
    h->size=bytes; ++m->live; m->bytes+=bytes; return h+1;
}
static void release(void *context,void *pointer)
{
    Memory *m=context; Header *h=(Header *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size; free(h);
}
static BeamCodeEntry *entry(BeamCodeSpace *space,BeamCodeModule *module,const char *name)
{
    BeamCodeEntry *result; Eterm atom;
    CHECK(beam_atoms_find(space->atoms,name,strlen(name),&atom)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(space,beam_code_module_name(module),atom,1,&result)==BEAM_CODE_OK); return result;
}
static BeamProcessStatus finish(BeamProcess *p)
{
    for(size_t i=0;i<100;++i) {
        BeamProcessStatus status=beam_process_run(p,1000,128);
        if(status!=BEAM_PROCESS_YIELDED) return status;
    }
    CHECK(0); return BEAM_PROCESS_INVALID;
}
static void check_empty(BeamProcess *p,size_t capacity)
{
    Eterm value=beam_process_result(p); BeamBitstringView view;
    CHECK(beam_bitstring_view(value,&view) && !view.bit_size && !view.bit_offset);
    CHECK(is_boxed(value) && *boxed_val(value)==BEAM_HEADER_SUB_BITS);
    BeamSubBits *sub=(BeamSubBits *)boxed_val(value); BeamBinRef *ref=(BeamBinRef *)boxed_val(sub->orig);
    CHECK(ref->thing_word==BEAM_HEADER_BIN_REF && ref->val->orig_size==(Sint)capacity);
    CHECK(sub->start==0 && sub->end==0 && (sub->base_flags&3)==BEAM_SUB_WRITABLE);
    CHECK(atomic_load(&ref->val->intern.refc)==1 && p->writable.overhead==capacity/sizeof(Eterm));
    for(size_t i=0;i<capacity;++i) CHECK(ref->val->orig_bytes[i]==0);
}
static void capacities(const BeamCodeEntry *init)
{
    const Sint values[]={0,1,64,65,1024,65536,BEAM_MAX_BINARY_BYTES,-1,MIN_SMALL};
    for(size_t i=0;i<sizeof(values)/sizeof(*values);++i) {
        BeamProcess *p; Eterm input=make_small(values[i]);
        size_t capacity=values[i]>=0?(size_t)values[i]:1024;
        CHECK(beam_process_create(init,&input,1,256,&p)==BEAM_PROCESS_READY);
        CHECK(finish(p)==BEAM_PROCESS_DONE); check_empty(p,capacity);
        CHECK(p->last_native_cost>=1+(capacity+1023)/1024);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE); check_empty(p,capacity); beam_process_destroy(p);
    }
    for(size_t i=0;i<4;++i) {
        BeamProcess *p; Eterm input=i?am_false:NIL;
        CHECK(beam_process_create(init,&input,1,256,&p)==BEAM_PROCESS_READY);
        if(i>=2) { p->htop[0]=_make_header(2,i==2?POS_BIG_SUBTAG:NEG_BIG_SUBTAG); p->htop[1]=0; p->htop[2]=1; p->reg[0]=make_boxed(p->htop); p->htop+=3; }
        CHECK(finish(p)==BEAM_PROCESS_DONE); check_empty(p,1024); beam_process_destroy(p);
    }
    unsigned char bytes[65]; memset(bytes,0x47,sizeof(bytes)); BeamProcess *p;
    CHECK(beam_process_create_binary(init,bytes,sizeof(bytes),256,&p)==BEAM_PROCESS_READY);
    CHECK(finish(p)==BEAM_PROCESS_DONE); check_empty(p,1024);
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE && !p->off_heap.first); check_empty(p,1024); beam_process_destroy(p);
}
static void stop_at_init(BeamProcess *p)
{
    for(size_t i=0;i<100 && *p->i!=op_bs_init_writable;++i) CHECK(beam_process_run(p,1,128)==BEAM_PROCESS_YIELDED);
    CHECK(*p->i==op_bs_init_writable);
}
static void failures(const BeamCodeEntry *init,const BeamCodeEntry *large,const BeamCodeEntry *saved,Memory *m)
{
    size_t live=m->live,balance=m->bytes;
    for(size_t fail=1;fail<=2;++fail) {
        BeamProcess *p; Eterm input=make_small(64); CHECK(beam_process_create(init,&input,1,256,&p)==BEAM_PROCESS_READY);
        stop_at_init(p); p->heap_reserved=(size_t)(p->stop-p->htop)-S_RESERVED;
        size_t calls=m->calls; Eterm *heap=p->heap; const BeamInstr *pc=p->i;
        m->fail=calls+fail;
        CHECK(beam_process_run(p,100,128)==BEAM_PROCESS_NO_MEMORY && p->heap==heap && p->i==pc && p->reg[0]==input);
        CHECK(!p->writable.first && beam_process_exception(p)==THE_NON_VALUE && beam_process_result(p)==THE_NON_VALUE);
        m->fail=0; beam_process_destroy(p); CHECK(m->live==live && m->bytes==balance);
        CHECK(beam_process_create(init,&input,1,256,&p)==BEAM_PROCESS_READY && finish(p)==BEAM_PROCESS_DONE);
        check_empty(p,64); beam_process_destroy(p); CHECK(m->live==live && m->bytes==balance);
    }
    /* Budget yield is after publication at the next actual PC, never a replay
     * of the allocating opcode. Resumption performs no second initialization. */
    BeamProcess *p; Eterm input=NIL; CHECK(beam_process_create(large,&input,1,256,&p)==BEAM_PROCESS_READY);
    stop_at_init(p); const BeamInstr *pc=p->i;
    CHECK(beam_process_run(p,100,4)==BEAM_PROCESS_YIELDED && p->i==pc+1 && p->writable.first);
    size_t calls=m->calls; CHECK(finish(p)==BEAM_PROCESS_DONE && m->calls==calls); check_empty(p,65536); beam_process_destroy(p);
    unsigned char bytes[65]; memset(bytes,0x6b,sizeof(bytes));
    CHECK(beam_process_create_binary(saved,bytes,sizeof(bytes),256,&p)==BEAM_PROCESS_READY); stop_at_init(p);
    p->heap_reserved=(size_t)(p->stop-p->htop)-S_RESERVED; size_t collections=p->collections;
    CHECK(finish(p)==BEAM_PROCESS_DONE && p->collections>collections);
    BeamBitstringView view; CHECK(beam_bitstring_view(beam_process_result(p),&view) && view.bit_size==sizeof(bytes)*8 && !view.bit_offset);
    CHECK(!memcmp(view.data,bytes,sizeof(bytes))); beam_process_destroy(p);
    CHECK(m->live==live && m->bytes==balance);
}
static void limit(const BeamCodeEntry *init,Memory *m)
{
    BeamProcess *p; Eterm input=make_small(BEAM_MAX_BINARY_BYTES+1u);
    CHECK(beam_process_create(init,&input,1,256,&p)==BEAM_PROCESS_READY); stop_at_init(p); size_t calls=m->calls;
    CHECK(beam_process_run(p,100,128)==BEAM_PROCESS_LIMIT && m->calls==calls && p->reg[0]==input);
    CHECK(p->freason==BEAM_EXC_NULL && beam_process_exception(p)==THE_NON_VALUE && beam_process_result(p)==THE_NON_VALUE);
    CHECK(beam_process_run(p,100,128)==BEAM_PROCESS_LIMIT); beam_process_destroy(p);
}
static BeamTaskStatus wait_task(BeamTask *task)
{
    for(size_t i=0;i<5000;++i) { BeamTaskStatus s=beam_task_status(task); if(s!=BEAM_TASK_PENDING) return s; beam_sleep_ns(1000000); }
    CHECK(0); return BEAM_TASK_PENDING;
}
static void worker(BeamEngine *engine,BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    const char *names[]={"loop","large","limit","saved"}; BeamCodeEntry *entries[4]; BeamTask *tasks[4];
    unsigned char bytes[65]; memset(bytes,0x59,sizeof(bytes));
    /* Acquire every raw handle before worker creation. */
    for(size_t i=0;i<4;++i) entries[i]=entry(space,module,names[i]);
    BeamCodeEntry *init=entry(space,module,"init"); BeamTask *attempt;
    atomic_store(&m->fail_worker,1);
    CHECK(beam_task_create_binary(engine,init,bytes,sizeof(bytes),&attempt)==BEAM_ENGINE_OK);
    CHECK(wait_task(attempt)==BEAM_TASK_NO_MEMORY && beam_task_exception(attempt)==THE_NON_VALUE); beam_task_release(attempt);
    CHECK(!atomic_load(&m->fail_worker));
    CHECK(beam_task_create_binary(engine,init,bytes,sizeof(bytes),&attempt)==BEAM_ENGINE_OK);
    CHECK(wait_task(attempt)==BEAM_TASK_DONE); beam_task_release(attempt);
    for(size_t i=0;i<4;++i) CHECK(beam_task_create_binary(engine,entries[i],bytes,sizeof(bytes),&tasks[i])==BEAM_ENGINE_OK);
    CHECK(wait_task(tasks[1])==BEAM_TASK_DONE && wait_task(tasks[2])==BEAM_TASK_LIMIT && wait_task(tasks[3])==BEAM_TASK_DONE);
    CHECK(beam_task_exception(tasks[2])==THE_NON_VALUE && beam_task_result(tasks[2])==THE_NON_VALUE);
    CHECK(atomic_load(&m->worker_allocations)>0 && beam_task_status(tasks[0])==BEAM_TASK_PENDING);
    beam_task_cancel(tasks[0]); CHECK(beam_task_status(tasks[0])==BEAM_TASK_CANCELLED);
    for(size_t i=0;i<4;++i) beam_task_release(tasks[i]);
    beam_engine_enter(engine); beam_code_entry_release(init); for(size_t i=0;i<4;++i) beam_code_entry_release(entries[i]); beam_engine_leave(engine);
    puts("CORE_WRITABLE_INIT_WORKER_OK off_host_allocation=true worker_oom_retry=true peer_progress=true explicit_limit=true cancellation=true");
}
static void reference_values(const BeamCodeEntry *init,const BeamCodeEntry *saved)
{
    const Eterm values[]={make_small(0),make_small(1),make_small(-1),make_small(1024),am_false,NIL};
    const char *names[]={"zero","one","negative","capacity","atom","nil","big","binary","saved"};
    for(size_t i=0;i<9;++i) {
        BeamProcess *p; Eterm input=i<6?values[i]:NIL; unsigned char bytes[65]; memset(bytes,107,sizeof(bytes));
        if(i>=7) CHECK(beam_process_create_binary(i==8?saved:init,bytes,sizeof(bytes),256,&p)==BEAM_PROCESS_READY);
        else CHECK(beam_process_create(init,&input,1,256,&p)==BEAM_PROCESS_READY);
        if(i==6) { p->htop[0]=_make_header(2,POS_BIG_SUBTAG); p->htop[1]=0; p->htop[2]=1; p->reg[0]=make_boxed(p->htop); p->htop+=3; }
        CHECK(finish(p)==BEAM_PROCESS_DONE); BeamBitstringView view;
        CHECK(beam_bitstring_view(beam_process_result(p),&view) && !view.bit_offset && !(view.bit_size%8));
        printf("%s:%zu",names[i],view.bit_size/8); if(i==8) printf(":%u",view.data[0]); putchar('\n');
        beam_process_destroy(p);
    }
}
int main(int argc,char **argv)
{
    CHECK(beam_instruction_supported(op_bs_init_writable) && beam_instruction_supported(op_i_bs_create_bin_jIWdW));
    if(argc==1) { puts("CORE_WRITABLE_INIT_GATE_OK whole_case=true bs_create_bin=true"); return 0; }
    int reference=argc==3 && !strcmp(argv[1],"--reference"); CHECK(argc==2 || reference);
    FILE *f=fopen(argv[argc-1],"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *data=malloc((size_t)size); CHECK(data && fread(data,1,(size_t)size,f)==(size_t)size && !fclose(f));
    on_host_thread=1; Memory m={0}; BeamSystemAllocator callbacks={&m,allocate,release}; BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error;
    CHECK(beam_engine_create(&callbacks,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,data,(size_t)size,&module,&error)==BEAM_CODE_OK); free(data);
    BeamCodeEntry *init=entry(space,module,"init"),*large=entry(space,module,"large"),*saved=entry(space,module,"saved");
    if(reference) reference_values(init,saved);
    else { capacities(init); failures(init,large,saved,&m); limit(init,&m); }
    beam_code_entry_release(init); beam_code_entry_release(large); beam_code_entry_release(saved);
    if(!reference) worker(engine,space,module,&m);
    beam_engine_enter(engine); CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK); beam_engine_leave(engine);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    if(!reference) puts("CORE_WRITABLE_INIT_EXECUTION_OK standard_beam=true native_capacity_defaults=true zeroed_owned_backing=true y_gc=true failure_prefixes=2 fresh_process_retry=true post_publication_yield=true no_replay=true limit_not_exception=true physical_retirement=true bs_create_bin=true");
    return 0;
}
