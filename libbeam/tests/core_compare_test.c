/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "term_compare.h"
#include "process_internal.h"
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct { size_t calls,fail,live,bytes; } Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t size)
{
    Memory *m=context; Header *h;
    if(++m->calls==m->fail) return NULL;
    h=malloc(sizeof(*h)+size); if(!h) return NULL;
    h->size=size; ++m->live; m->bytes+=size; return h+1;
}
static void release(void *context,void *pointer)
{
    Memory *m=context; Header *h=(Header *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size;
    memset(pointer,0xa5,h->size); free(h);
}
static Eterm tree(Eterm *storage,size_t depth)
{
    size_t i; Eterm result=make_small(7);
    for(i=0;i<depth;++i) { result=TUPLE2(storage,result,make_small(i)); storage+=3; }
    return result;
}
static void equal(BeamAllocDomain *domain,Eterm a,Eterm b,int expected)
{
    int same=-1; CHECK(beam_term_equal(domain,a,b,&same)==BEAM_ALLOC_OK && same==expected);
    same=-1; CHECK(beam_term_equal(domain,b,a,&same)==BEAM_ALLOC_OK && same==expected);
}
static void loose_equal(BeamAllocDomain *domain,Eterm a,Eterm b,int expected)
{
    int same=-1; CHECK(beam_term_loose_equal(domain,a,b,&same)==BEAM_ALLOC_OK && same==expected);
    same=-1; CHECK(beam_term_loose_equal(domain,b,a,&same)==BEAM_ALLOC_OK && same==expected);
}
static void components(void)
{
    Memory m={0}; BeamSystemAllocator allocator={&m,allocate,release}; BeamAllocDomain *domain;
    Eterm a[384],b[384],av,bv,empty_a[2],empty_b[2],list_a[2],list_b[2]; size_t i,calls,live,bytes;
    Eterm big_a[]={_make_header(1,POS_BIG_SUBTAG),UINT64_C(1)<<63};
    Eterm big_b[]={_make_header(1,POS_BIG_SUBTAG),UINT64_C(1)<<63};
    Eterm float_a[]={_make_header(1,FLOAT_SUBTAG),0},float_b[]={_make_header(1,FLOAT_SUBTAG),0};
    Eterm float_one[]={_make_header(1,FLOAT_SUBTAG),UINT64_C(0x3ff0000000000000)};
    Eterm float_fraction[]={_make_header(1,FLOAT_SUBTAG),UINT64_C(0x3ff8000000000000)};
    Eterm float_two53[]={_make_header(1,FLOAT_SUBTAG),UINT64_C(0x4340000000000000)};
    Eterm float_negative_zero[]={_make_header(1,FLOAT_SUBTAG),UINT64_C(0x8000000000000000)};
    Eterm float_nan[]={_make_header(1,FLOAT_SUBTAG),UINT64_C(0x7ff8000000000000)};
    CHECK(beam_alloc_domain_create(&allocator,&domain)==BEAM_ALLOC_OK);
    equal(domain,NIL,NIL,1); equal(domain,NIL,make_small(0),0);
    equal(domain,make_atom(10),make_atom(10),1); equal(domain,make_atom(10),make_small(10),0);
    equal(domain,make_boxed(big_a),make_boxed(big_b),1); big_b[1]++;
    equal(domain,make_boxed(big_a),make_boxed(big_b),0);
    equal(domain,make_boxed(float_a),make_boxed(float_b),1); float_b[1]=UINT64_C(1)<<63;
    equal(domain,make_boxed(float_a),make_boxed(float_b),0);
    equal(domain,make_small(0),make_boxed(float_a),0);
    loose_equal(domain,make_small(1),make_boxed(float_one),1);
    loose_equal(domain,make_small(1),make_boxed(float_fraction),0);
    loose_equal(domain,make_small(INT64_C(9007199254740992)),make_boxed(float_two53),1);
    loose_equal(domain,make_small(INT64_C(9007199254740993)),make_boxed(float_two53),0);
    loose_equal(domain,make_small(0),make_boxed(float_negative_zero),1);
    loose_equal(domain,make_small(1),make_boxed(float_nan),0);
    CHECK(beam_term_tuple(empty_a,2,NULL,0,&av) && beam_term_tuple(empty_b,2,NULL,0,&bv)); equal(domain,av,bv,1);
    av=CONS(list_a,make_small(1),make_atom(3)); bv=CONS(list_b,make_small(1),make_atom(3));
    equal(domain,av,bv,1); list_b[1]=NIL; equal(domain,av,bv,0);
    av=tree(a,128); bv=tree(b,128); calls=m.calls; live=m.live; bytes=m.bytes;
    { int same; CHECK(beam_term_equal(domain,av,bv,&same)==BEAM_ALLOC_OK && same); }
    calls=m.calls-calls; CHECK(calls>1 && m.live==live && m.bytes==bytes);
    for(i=1;i<=calls;++i) {
        int same=42; m.fail=m.calls+i;
        CHECK(beam_term_equal(domain,av,bv,&same)==BEAM_ALLOC_NO_MEMORY && same==42);
        CHECK(m.live==live && m.bytes==bytes); m.fail=0; equal(domain,av,bv,1);
    }
    equal(domain,av,av|TAG_LITERAL_PTR,1);
    b[1]=make_small(8); equal(domain,av,bv,0);
    av=bv=make_small(7);
    for(i=0;i<128;++i) { av=CONS(a+2*i,av,NIL); bv=CONS(b+2*i,bv,NIL); }
    equal(domain,av,bv,1); b[0]=make_small(8); equal(domain,av,bv,0);
    {
        unsigned char data[65]; Eterm heap[32],*top=heap,small,large; BeamOffHeap offheap={0};
        memset(data,0xff,sizeof(data));
        CHECK(beam_bitstring_build(domain,&offheap,&top,data,512,0,&small)==BEAM_ALLOC_OK);
        CHECK(beam_bitstring_build(domain,&offheap,&top,data,520,0,&large)==BEAM_ALLOC_OK);
        ((BeamSubBits *)boxed_val(large))->end=512; equal(domain,small,large,1);
        ((BeamSubBits *)boxed_val(large))->start=3; boxed_val(small)[1]=509;
        equal(domain,small,large,1); beam_offheap_clear(&offheap);
    }
    CHECK(m.live==live && m.bytes==bytes && beam_alloc_domain_destroy(domain)==BEAM_ALLOC_OK);
    CHECK(!m.live && !m.bytes);
    printf("CORE_COMPARE_COMPONENT_OK deep_terms=true scratch_failure_prefixes=%zu retry=true signed_zero=true improper_lists=true\n",calls);
}
static void bit(unsigned char *p,size_t n,unsigned value)
{
    unsigned char mask=(unsigned char)(1u<<(7-(n&7)));
    if(value) p[n/8]|=mask; else p[n/8]&=(unsigned char)~mask;
}
static void bits(void)
{
    unsigned char a[40],b[40]; size_t ao,bo,n,i;
    for(ao=0;ao<16;++ao) for(bo=0;bo<16;++bo) for(n=0;n<=257;++n) {
        BeamBitstringView av={a,ao,n},bv={b,bo,n};
        memset(a,0xa5,sizeof(a)); memset(b,0x5a,sizeof(b));
        for(i=0;i<n;++i) { unsigned value=(unsigned)((i*13+i/7)&1); bit(a,ao+i,value); bit(b,bo+i,value); }
        CHECK(beam_bitstrings_equal(av,bv));
        if(n) { b[(bo+n/2)/8]^=(unsigned char)(1u<<(7-((bo+n/2)&7))); CHECK(!beam_bitstrings_equal(av,bv)); }
    }
    {
        size_t page=(size_t)sysconf(_SC_PAGESIZE); void *ma,*mb; unsigned char *ap,*bp;
        CHECK(page>=80);
        ma=mmap(NULL,page*2,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        mb=mmap(NULL,page*2,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        CHECK(ma!=MAP_FAILED && mb!=MAP_FAILED);
        CHECK(!mprotect((unsigned char *)ma+page,page,PROT_NONE) && !mprotect((unsigned char *)mb+page,page,PROT_NONE));
        ap=(unsigned char *)ma+page-80; bp=(unsigned char *)mb+page-80;
        memset(ap,0xbd,80); memset(bp,0xbd,80);
        for(i=0;i<8;++i) {
            BeamBitstringView av={ap,i,640-i},bv={bp,i,640-i};
            CHECK(beam_bitstrings_equal(av,bv)); bp[79]^=1;
            CHECK(!beam_bitstrings_equal(av,bv)); bp[79]^=1;
        }
        CHECK(!munmap(ma,page*2) && !munmap(mb,page*2));
    }
    puts("CORE_COMPARE_BITS_OK offsets=16 lengths=258 unequal=true exact_payload_guard_pages=true");
}
static Eterm atom(BeamCodeSpace *space,const char *name)
{
    Eterm value; CHECK(beam_atoms_find(space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value;
}
static BeamProcess *comparison(BeamCodeSpace *space,BeamCodeModule *module,const char *function,int different)
{
    BeamCodeEntry *entry; BeamProcess *process; Eterm args[2]={NIL,NIL};
    CHECK(beam_code_entry_acquire(space,module->name,atom(space,function),2,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,args,2,800,&process)==BEAM_PROCESS_READY); beam_code_entry_release(entry);
    /* Real owned heap terms, not host pointers or a second instruction evaluator. */
    process->reg[0]=tree(process->htop,128); process->htop+=384;
    process->reg[1]=tree(process->htop,128);
    if(different) process->htop[1]=make_small(8);
    process->htop+=384; return process;
}
static void result(BeamProcess *p,const char *expected)
{
    BeamBitstringView view; size_t i;
    for(i=0;i<100 && (p->status==BEAM_PROCESS_READY || p->status==BEAM_PROCESS_YIELDED);++i)
        beam_process_run(p,1,4);
    CHECK(p->status==BEAM_PROCESS_DONE && beam_bitstring_view(beam_process_result(p),&view));
    CHECK(!view.bit_offset && view.bit_size==strlen(expected)*8 && !memcmp(view.data,expected,strlen(expected)));
}
static void literal_branches(BeamCodeSpace *space,BeamCodeModule *module,Memory *memory)
{
    const char *functions[]={"literal","not_literal"}; size_t f;
    for(f=0;f<2;++f) {
        BeamCodeEntry *entry; BeamProcess *p; Eterm argument=NIL;
        CHECK(beam_code_entry_acquire(space,module->name,atom(space,functions[f]),1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&argument,1,40,&p)==BEAM_PROCESS_READY);
        p->reg[0]=tree(p->htop,8); p->htop+=24;
        memory->fail=memory->calls+1; CHECK(beam_process_run(p,100,100)==BEAM_PROCESS_NO_MEMORY);
        memory->fail=0; beam_process_destroy(p);
        CHECK(beam_process_create(entry,&argument,1,40,&p)==BEAM_PROCESS_READY);
        p->reg[0]=tree(p->htop,8); p->htop+=24;
        result(p,"equal"); beam_process_destroy(p);
        CHECK(beam_process_create(entry,&argument,1,40,&p)==BEAM_PROCESS_READY);
        result(p,"different"); beam_process_destroy(p); beam_code_entry_release(entry);
    }
    {
        BeamCodeEntry *entry; BeamProcess *p; Eterm argument=NIL;
        CHECK(beam_code_entry_acquire(space,module->name,atom(space,"nilish"),1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&argument,1,40,&p)==BEAM_PROCESS_READY);
        result(p,"nil"); beam_process_destroy(p); beam_code_entry_release(entry);
        CHECK(beam_code_entry_acquire(space,module->name,atom(space,"empty"),1,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,&argument,1,40,&p)==BEAM_PROCESS_READY);
        CHECK(beam_process_run(p,100,100)==BEAM_PROCESS_EXCEPTION);
        CHECK(beam_process_exception(p)==atom(space,"function_clause"));
        beam_process_destroy(p); beam_code_entry_release(entry);
    }
}
static void execution(const char *path)
{
    Memory m={0}; BeamSystemAllocator allocator={&m,allocate,release}; BeamEngine *engine;
    BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error; BeamProcess *p;
    FILE *file=fopen(path,"rb"); long length; unsigned char *data; size_t i,calls,live,bytes;
    CHECK(file && !fseek(file,0,SEEK_END)); length=ftell(file); CHECK(length>0 && length<8*1024*1024 && !fseek(file,0,SEEK_SET));
    data=malloc((size_t)length); CHECK(data && fread(data,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(&allocator,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    { BeamCodeStatus status=beam_code_load(space,data,(size_t)length,&module,&error);
      if(status!=BEAM_CODE_OK) fprintf(stderr,"load status=%d stage=%s\n",status,error.stage);
      CHECK(status==BEAM_CODE_OK); } free(data);
    p=comparison(space,module,"same",0); CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY);
    calls=m.calls; result(p,"equal"); calls=m.calls-calls; CHECK(calls>1); beam_process_destroy(p);
    p=comparison(space,module,"same",1); result(p,"different"); beam_process_destroy(p);
    p=comparison(space,module,"different",0); result(p,"equal"); beam_process_destroy(p);
    p=comparison(space,module,"different",1); result(p,"different"); beam_process_destroy(p);
    for(i=1;i<=calls*2;++i) {
        const char *function=i<=calls?"same":"different";
        p=comparison(space,module,function,0); live=m.live; bytes=m.bytes; m.fail=m.calls+(i-1)%calls+1;
        CHECK(beam_process_run(p,100,100)==BEAM_PROCESS_NO_MEMORY);
        CHECK(m.live==live && m.bytes==bytes && beam_process_result(p)==THE_NON_VALUE);
        m.fail=0; beam_process_destroy(p);
        p=comparison(space,module,function,0); result(p,"equal"); beam_process_destroy(p);
    }
    literal_branches(space,module,&m);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    puts("CORE_COMPARE_EXECUTION_OK generated_eq_ne=true deep_gc_roots=true scratch_oom_not_inequality=true retry=true");
}
int main(int argc,char **argv)
{
    components(); bits(); CHECK(argc==1 || argc==2); if(argc==2) execution(argv[1]); return 0;
}
