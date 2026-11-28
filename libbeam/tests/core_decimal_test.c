/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#define _POSIX_C_SOURCE 200809L
#include "process_internal.h"
#include "big.h"
#include "world_internal.h"
#include <stdio.h>
#include <time.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct {
    size_t calls,fail,live,bytes;
    pthread_t host; uintptr_t worker_large_base; int worker_large_released;
} Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t size)
{
    Memory *m=context; Header *h;
    if(++m->calls==m->fail) return NULL;
    h=malloc(sizeof(*h)+size); CHECK(h); h->size=size; ++m->live; m->bytes+=size;
    if(!pthread_equal(m->host,pthread_self()) && size>1024*1024 && !m->worker_large_base) m->worker_large_base=(uintptr_t)(h+1);
    return h+1;
}
static void release(void *context,void *pointer)
{
    Memory *m=context; Header *h=(Header *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size;
    if((uintptr_t)pointer==m->worker_large_base) m->worker_large_released=1;
    memset(pointer,0xa5,h->size); free(h);
}
static void text(BeamDecimalView view,const char *expected)
{ CHECK(view.data && view.size==strlen(expected) && !memcmp(view.data,expected,view.size)); }
static char *power_of_two(unsigned bits)
{
    /* Independent oracle: decimal digit doubling, not native limb division. */
    size_t capacity=bits+2,n=1,j; unsigned i; unsigned char *digits=calloc(capacity,1);
    char *result=malloc(capacity); CHECK(digits && result); digits[0]=1;
    for(i=0;i<bits;++i) {
        unsigned carry=0;
        for(j=0;j<n;++j) { unsigned value=digits[j]*2+carry; digits[j]=(unsigned char)(value%10); carry=value/10; }
        if(carry) digits[n++]=(unsigned char)carry;
    }
    for(j=0;j<n;++j) result[j]=(char)('0'+digits[n-1-j]); result[n]=0; free(digits); return result;
}
static BeamDecimalView finish(BeamDecimal *d,size_t capacity,Memory *m)
{
    size_t work,steps=0,calls=m->calls;
    while(!beam_decimal_step(d,1,&work)) {
        CHECK(work && work<=capacity && !beam_decimal_view(d).data && ++steps<100000);
    }
    CHECK(work<=capacity && calls==m->calls); return beam_decimal_view(d);
}
static void components(BeamAllocDomain *domain,Memory *m)
{
    const Sint smalls[]={0,1,-1,MIN_SMALL,MAX_SMALL,INT64_MIN,INT64_MAX};
    unsigned char small[BEAM_DECIMAL_SMALL_BYTES]; Eterm words[3]; BeamDecimal *d;
    size_t i,n,live=m->live,bytes=m->bytes; char expected[128]; uint64_t state=17;
    for(i=0;i<sizeof(smalls)/sizeof(smalls[0]);++i) {
        snprintf(expected,sizeof(expected),"%lld",(long long)smalls[i]); text(beam_decimal_small(smalls[i],small),expected);
    }
    for(i=0;i<10000;++i) {
        __uint128_t value,copy; char *end=expected+sizeof(expected)-1,*p=end; *end=0;
        state=state*UINT64_C(6364136223846793005)+1; words[1]=state;
        state=state*UINT64_C(6364136223846793005)+1; words[2]=state|1;
        value=((__uint128_t)words[2]<<64)|words[1]; copy=value;
        do { *--p=(char)('0'+copy%10); copy/=10; } while(copy);
        if(i&1) *--p='-'; words[0]=_make_header(2,(i&1)?NEG_BIG_SUBTAG:POS_BIG_SUBTAG);
        CHECK(beam_decimal_create(domain,make_boxed(words),&d)==BEAM_ALLOC_OK);
        text(finish(d,2,m),p); CHECK(words[1]==(Uint)value && words[2]==(Uint)(value>>64)); beam_decimal_destroy(d);
    }
    for(n=1;n<=128;n*=2) {
        Eterm *input=calloc(n+1,sizeof(Eterm)); char *oracle=power_of_two((unsigned)(n*64-1));
        CHECK(input); input[0]=_make_header(n,POS_BIG_SUBTAG); input[n]=(Uint)1<<63;
        CHECK(beam_decimal_create(domain,make_boxed(input),&d)==BEAM_ALLOC_OK);
        memset(input,0xa5,(n+1)*sizeof(Eterm)); free(input); /* continuation owns its copy */
        text(finish(d,n,m),oracle); beam_decimal_destroy(d); free(oracle);
    }
    words[0]=_make_header(1,POS_BIG_SUBTAG); words[1]=UINTPTR_MAX;
    m->fail=m->calls+1; d=(BeamDecimal *)1;
    CHECK(beam_decimal_create(domain,make_boxed(words),&d)==BEAM_ALLOC_NO_MEMORY && !d && m->live==live && m->bytes==bytes);
    m->fail=0; CHECK(beam_decimal_create(domain,make_boxed(words),&d)==BEAM_ALLOC_OK);
    text(finish(d,1,m),"18446744073709551615"); beam_decimal_destroy(d);
    {
        Eterm *input=calloc(BEAM_BIG_ARITY_MAX+1,sizeof(Eterm)); size_t work;
        CHECK(input); input[0]=_make_header(BEAM_BIG_ARITY_MAX,POS_BIG_SUBTAG); input[BEAM_BIG_ARITY_MAX]=1;
        CHECK(beam_decimal_create(domain,make_boxed(input),&d)==BEAM_ALLOC_OK); free(input);
        CHECK(!beam_decimal_step(d,1,&work) && work==BEAM_BIG_ARITY_MAX);
        CHECK(beam_alloc_domain_destroy(domain)==BEAM_ALLOC_BUSY); beam_decimal_destroy(d);
    }
    CHECK(m->live==live && m->bytes==bytes);
    puts("CORE_DECIMAL_COMPONENT_OK oracle_128bit=10000 independent_decimal_doubling=true copied_input=true bounded_passes=true maximum_partial_retirement=true scratch_oom_retry=true execution=false");
}
static Eterm atom(BeamCodeSpace *space,const char *name)
{ Eterm value; CHECK(beam_atoms_find(space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value; }
static BeamProcess *start(BeamCodeSpace *space,BeamCodeModule *module,const char *function,size_t arity,size_t words)
{
    BeamCodeEntry *entry; BeamProcess *p; Eterm args[2]={NIL,NIL};
    CHECK(beam_code_entry_acquire(space,module->name,atom(space,function),(unsigned)arity,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,args,arity,words,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); return p;
}
static size_t run(BeamProcess *p,int collect)
{
    size_t i,continuations=0;
    for(i=0;i<100000 && (p->status==BEAM_PROCESS_READY || p->status==BEAM_PROCESS_YIELDED);++i) {
        beam_process_run(p,1,4);
        if(p->decimal) { ++continuations; CHECK(p->status==BEAM_PROCESS_YIELDED && *p->i==op_call_bif_W); }
        if(collect && p->status==BEAM_PROCESS_YIELDED) CHECK(beam_process_collect(p,0)==BEAM_PROCESS_YIELDED);
    }
    CHECK(i<100000); return continuations;
}
static BeamDecimalView binary(BeamProcess *p)
{
    BeamBitstringView view; CHECK(p->status==BEAM_PROCESS_DONE && !p->decimal);
    CHECK(beam_bitstring_view(beam_process_result(p),&view) && !view.bit_offset && !(view.bit_size%8));
    return (BeamDecimalView){view.data,view.bit_size/8};
}
static void semantics(BeamCodeSpace *space,BeamCodeModule *module)
{
    BeamProcess *p; size_t i; char expected[32];
    const Sint values[]={0,1,-1,MIN_SMALL,MAX_SMALL};
    for(i=0;i<sizeof(values)/sizeof(values[0]);++i) {
        p=start(space,module,"number",1,5); p->reg[0]=make_small(values[i]); run(p,1);
        snprintf(expected,sizeof(expected),"%lld",(long long)values[i]); text(binary(p),expected); beam_process_destroy(p);
    }
    p=start(space,module,"sum",2,5); p->reg[0]=make_small(MAX_SMALL); p->reg[1]=make_small(1); run(p,1);
    text(binary(p),"576460752303423488"); beam_process_destroy(p);
    p=start(space,module,"negative",1,5); run(p,1); text(binary(p),"-18446744073709551617"); beam_process_destroy(p);
    for(i=0;i<2;++i) {
        char *expected=power_of_two(212+(unsigned)i);
        p=start(space,module,i?"boundary65":"boundary64",1,5); run(p,1);
        text(binary(p),expected); CHECK(binary(p).size==64+i && !!p->off_heap.first==(int)i);
        free(expected); beam_process_destroy(p);
    }
    p=start(space,module,"large",1,5); CHECK(run(p,1)>1);
    { char *expected=power_of_two(8192); text(binary(p),expected); free(expected); }
    CHECK(p->off_heap.first); beam_process_destroy(p);
    p=start(space,module,"number",1,5); run(p,0);
    CHECK(p->status==BEAM_PROCESS_EXCEPTION && beam_process_exception(p)==am_badarg); beam_process_destroy(p);
    p=start(space,module,"number",1,7); p->reg[0]=make_boxed(p->htop);
    *p->htop++=_make_header(1,FLOAT_SUBTAG); *p->htop++=0; run(p,1);
    CHECK(p->status==BEAM_PROCESS_EXCEPTION && beam_process_exception(p)==am_badarg && !p->decimal); beam_process_destroy(p);
}
static void pending_retirement(BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    size_t live=m->live,bytes=m->bytes,steps; BeamProcess *p=start(space,module,"slow",1,5);
    for(steps=0;steps<100 && !p->decimal;++steps) CHECK(beam_process_run(p,1,4)==BEAM_PROCESS_YIELDED);
    CHECK(p->decimal && *p->i==op_call_bif_W && p->current->function==am_integer_to_binary);
    {
        Eterm *heap=p->heap,root=p->reg[0]; BeamDecimal *continuation=p->decimal;
        size_t current_live=m->live,current_bytes=m->bytes; m->fail=m->calls+1;
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_NO_MEMORY && p->status==BEAM_PROCESS_YIELDED);
        CHECK(p->heap==heap && p->reg[0]==root && p->decimal==continuation && m->live==current_live && m->bytes==current_bytes);
        m->fail=0;
    }
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_YIELDED && beam_code_unload(module)==BEAM_CODE_BUSY);
    CHECK(beam_process_run(p,1,4)==BEAM_PROCESS_YIELDED && p->decimal);
    beam_process_destroy(p); CHECK(m->live==live && m->bytes==bytes);
}
static void failures(BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    size_t prefix,steps,live=m->live,bytes=m->bytes;
    {
        BeamProcess *p=start(space,module,"small",1,5);
        for(steps=0;steps<100 && *p->i!=op_call_bif_W;++steps) CHECK(beam_process_run(p,1,4)==BEAM_PROCESS_YIELDED);
        CHECK(steps<100); while(p->stop-p->htop>S_RESERVED) *p->htop++=NIL;
        m->fail=m->calls+1; run(p,0); m->fail=0;
        CHECK(p->status==BEAM_PROCESS_NO_MEMORY && !p->decimal); beam_process_destroy(p);
        CHECK(m->live==live && m->bytes==bytes);
    }
    /* Stop at the real BIF, after any generated allocate-zero prologue. The
     * three fallible steps are scratch, copying space, offheap output payload. */
    for(prefix=1;prefix<=3;++prefix) {
        BeamProcess *p=start(space,module,"large",1,5);
        for(steps=0;steps<100 && *p->i!=op_call_bif_W;++steps) CHECK(beam_process_run(p,1,4)==BEAM_PROCESS_YIELDED);
        CHECK(steps<100);
        while(p->stop-p->htop>S_RESERVED) *p->htop++=NIL;
        m->fail=m->calls+prefix; run(p,0); m->fail=0;
        CHECK(p->status==BEAM_PROCESS_NO_MEMORY && !p->decimal && beam_process_result(p)==THE_NON_VALUE);
        beam_process_destroy(p); CHECK(m->live==live && m->bytes==bytes);
        p=start(space,module,"large",1,5); run(p,0); CHECK(binary(p).size>64); beam_process_destroy(p);
    }
}
static void load_failures(BeamEngine *engine,Memory *m,BeamBytesView image)
{
    BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error; size_t calls,i,live,bytes;
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK); calls=m->calls;
    CHECK(beam_code_load(space,image.data,image.size,&module,&error)==BEAM_CODE_OK); calls=m->calls-calls;
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    for(i=1;i<=calls;++i) {
        CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK); live=m->live; bytes=m->bytes; m->fail=m->calls+i;
        CHECK(beam_code_load(space,image.data,image.size,&module,&error)==BEAM_CODE_NO_MEMORY && !module);
        CHECK(m->live==live && m->bytes==bytes); m->fail=0;
        CHECK(beam_code_load(space,image.data,image.size,&module,&error)==BEAM_CODE_OK);
        CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    }
    printf("CORE_DECIMAL_LOAD_OK failure_prefixes=%zu retry_each=true\n",calls);
}
static BeamBytesView name(const char *s) { return (BeamBytesView){(const unsigned char *)s,strlen(s)}; }
static void wait_call(BeamCall *call,BeamWorldStatus expected)
{
    size_t i; BeamBytesView view; BeamWorldStatus status=BEAM_WORLD_PENDING; const struct timespec pause={0,1000000};
    for(i=0;i<5000 && status==BEAM_WORLD_PENDING;++i) { status=beam_call_poll(call,&view); if(status==BEAM_WORLD_PENDING) nanosleep(&pause,NULL); }
    if(status!=expected) fprintf(stderr,"decimal worker status=%d expected=%d polls=%zu\n",status,expected,i);
    CHECK(status==expected && beam_call_consume(call)==BEAM_WORLD_OK); beam_call_release(call);
}
static void worker_retirement(BeamEngine *engine,Memory *m,BeamBytesView image)
{
    BeamWorld *a,*b; BeamCall *slow,*peer; BeamReclamation *reclamation; BeamBytesView empty={NULL,0};
    size_t i; int pending=0; const struct timespec pause={0,1000000};
    /* slow/1 runs until stopped: with the default budget it would end at the
     * work limit, and whether the host saw it in between would be a race. */
    BeamResourceOverrides unbounded={.has_work=1,.invocation_work=UINT64_MAX};
    CHECK(beam_world_create_with_overrides(engine,&unbounded,&a)==BEAM_WORLD_OK && beam_world_create(engine,&b)==BEAM_WORLD_OK);
    CHECK(beam_world_load(a,image)==BEAM_WORLD_OK && beam_world_load(b,image)==BEAM_WORLD_OK);
    CHECK(beam_world_start(b,name("decimal_slice"),name("small"),empty,&peer)==BEAM_WORLD_OK); wait_call(peer,BEAM_WORLD_OK);
    CHECK(beam_world_start(a,name("decimal_slice"),name("slow"),empty,&slow)==BEAM_WORLD_OK);
    uintptr_t seen_base=0; int seen_released=0; BeamWorldStatus seen_status=BEAM_WORLD_PENDING;
    for(i=0;i<5000 && !pending;++i) {
        beam_engine_enter(engine);
        seen_base=m->worker_large_base; seen_released=m->worker_large_released; seen_status=slow->status;
        pending=seen_base && !seen_released && seen_status==BEAM_WORLD_PENDING;
        beam_engine_leave(engine); if(!pending) nanosleep(&pause,NULL);
    }
    if(!pending) fprintf(stderr,"slow call never seen mid-allocation: large=%d released=%d status=%d polls=%zu\n",
                         seen_base!=0,seen_released,(int)seen_status,i);
    CHECK(pending);
    CHECK(beam_world_call(b,name("decimal_slice"),name("large"),empty,&peer)==BEAM_WORLD_OK); wait_call(peer,BEAM_WORLD_OK);
    CHECK(beam_world_stop(a,&reclamation)==BEAM_WORLD_OK); wait_call(slow,BEAM_WORLD_CANCELLED);
    for(i=0;i<5000 && beam_reclamation_poll(reclamation)==BEAM_WORLD_PENDING;++i) nanosleep(&pause,NULL);
    CHECK(beam_reclamation_poll(reclamation)==BEAM_WORLD_OK);
    beam_engine_enter(engine); CHECK(m->worker_large_released && !a->space && b->space); beam_engine_leave(engine);
    beam_reclamation_release(reclamation); beam_world_release(a);
    CHECK(beam_world_call(b,name("decimal_slice"),name("small"),empty,&peer)==BEAM_WORLD_OK); wait_call(peer,BEAM_WORLD_OK);
    beam_world_release(b);
    /* This witness isolates the 64 KiB transport boundary. Export-directory
     * work can legitimately exhaust the default invocation budget before a
     * 78,914-byte decimal result is ready; do not conflate those two limits. */
    BeamWorld *transport; BeamResourceOverrides output_only={.has_work=1,.invocation_work=UINT64_MAX};
    CHECK(beam_world_create_with_overrides(engine,&output_only,&transport)==BEAM_WORLD_OK);
    CHECK(beam_world_load(transport,image)==BEAM_WORLD_OK);
    CHECK(beam_world_start(transport,name("decimal_slice"),name("too_large"),empty,&peer)==BEAM_WORLD_OK); wait_call(peer,BEAM_WORLD_LIMIT);
    beam_world_release(transport);
    puts("CORE_DECIMAL_WORKER_OK real_continuation_allocation=true peer_progress=true cancelled_scratch_released=true physical_world_retirement=true oversized_result_refused=true");
}
static void execution(const char *path,Memory *m,BeamSystemAllocator *allocator)
{
    FILE *file=fopen(path,"rb"); long length; unsigned char *data;
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error; BeamCodeStatus status;
    CHECK(file && !fseek(file,0,SEEK_END)); length=ftell(file); CHECK(length>0 && length<8*1024*1024 && !fseek(file,0,SEEK_SET));
    data=malloc((size_t)length); CHECK(data && fread(data,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(allocator,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    status=beam_code_load(space,data,(size_t)length,&module,&error);
    if(status!=BEAM_CODE_OK) fprintf(stderr,"status=%d stage=%s offset=%zu\n",status,error.stage,error.offset);
    CHECK(status==BEAM_CODE_OK); semantics(space,module); pending_retirement(space,module,m); failures(space,module,m);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    load_failures(engine,m,(BeamBytesView){data,(size_t)length});
    worker_retirement(engine,m,(BeamBytesView){data,(size_t)length});
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); free(data);
    puts("CORE_DECIMAL_EXECUTION_OK real_bif=true continuation_gc=true offheap_result=true partial_destroy=true three_oom_prefixes=true retry=true");
}
int main(int argc,char **argv)
{
    Memory memory={0}; BeamSystemAllocator allocator={&memory,allocate,release}; BeamAllocDomain *domain;
    memory.host=pthread_self();
    CHECK(beam_alloc_domain_create(&allocator,&domain)==BEAM_ALLOC_OK); components(domain,&memory);
    CHECK(beam_alloc_domain_destroy(domain)==BEAM_ALLOC_OK && !memory.live && !memory.bytes);
    CHECK(argc==1 || argc==2); if(argc==2) execution(argv[1],&memory,&allocator);
    CHECK(!memory.live && !memory.bytes); return 0;
}
