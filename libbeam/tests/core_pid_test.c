/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "binary_match.h"
#include "message.h"
#include "reference.h"
#include "term_compare.h"
#include <stdio.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct { size_t calls,fail,live; } Memory;
static void *allocate(void *ctx,size_t size) { Memory *m=ctx; if(++m->calls==m->fail) return NULL; void *p=malloc(size); if(p) ++m->live; return p; }
static void release(void *ctx,void *p) { Memory *m=ctx; CHECK(m->live); --m->live; free(p); }
static BeamCodeModule *load(BeamCodeSpace *space,const char *path)
{
    FILE *f=fopen(path,"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long n=ftell(f); CHECK(n>0 && !fseek(f,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)n); CHECK(bytes && fread(bytes,1,(size_t)n,f)==(size_t)n && !fclose(f));
    BeamCodeModule *module=NULL; BeamBeamError error;
    BeamCodeStatus status=beam_code_load(space,bytes,(size_t)n,&module,&error); free(bytes);
    if(status!=BEAM_CODE_OK) fprintf(stderr,"load %d %s %zu\n",status,error.stage,error.offset);
    CHECK(status==BEAM_CODE_OK); return module;
}
static BeamCodeEntry *entry(BeamCodeSpace *s,BeamCodeModule *m,const char *name,unsigned arity)
{
    Eterm atom; BeamCodeEntry *e; CHECK(beam_atoms_find(s->atoms,name,strlen(name),&atom)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(s,beam_code_module_name(m),atom,arity,&e)==BEAM_CODE_OK); return e;
}
static BeamProcess *create(BeamCodeEntry *e)
{
    Eterm args[]={NIL,NIL}; BeamProcess *p; CHECK(e->entry->info.mfa.arity<=2);
    CHECK(beam_process_create(e,args,e->entry->info.mfa.arity,64,&p)==BEAM_PROCESS_READY); return p;
}
static BeamProcessStatus finish(BeamProcess *p)
{
    BeamProcessStatus s; do { s=beam_process_run(p,1000,128); } while(s==BEAM_PROCESS_YIELDED); return s;
}
static void table(BeamCodeSpace *space,BeamCodeEntry *e,Memory *m)
{
    BeamPidTable *t=NULL; size_t before=m->live;
    m->fail=m->calls+1; CHECK(beam_pid_table_create(space,8,&t)==BEAM_PID_NO_MEMORY && !t && m->live==before); m->fail=0;
    CHECK(beam_pid_table_create(space,8,&t)==BEAM_PID_OK); BeamProcess *p[9]; Eterm old[8];
    for(size_t round=0;round<100;++round) {
        for(size_t i=0;i<9;++i) p[i]=create(e);
        for(size_t i=0;i<8;++i) {
            CHECK(beam_pid_insert(t,&p[i]->identity,p[i])==BEAM_PID_OK);
            CHECK(p[i]->identity.id==(((round*8+i)<<4)|_TAG_IMMED1_PID));
            if(round) CHECK(!beam_pid_lookup(t,old[i]));
            old[i]=p[i]->identity.id; CHECK(beam_pid_lookup(t,old[i])==p[i]);
        }
        CHECK(beam_pid_count(t)==8 && beam_pid_table_destroy(t)==BEAM_PID_BUSY);
        CHECK(beam_pid_insert(t,&p[8]->identity,p[8])==BEAM_PID_FULL && !p[8]->identity.owner);
        for(size_t i=0;i<8;++i) {
            CHECK(beam_pid_remove(t,&p[i]->identity)==BEAM_PID_OK && !beam_pid_lookup(t,old[i]));
            CHECK(beam_pid_remove(t,&p[i]->identity)==BEAM_PID_INVALID);
        }
        for(size_t i=0;i<9;++i) beam_process_destroy(p[i]);
    }
    /* Reach the final generation without trillions of allocations. Only the
     * generation bits change: native slot membership/free-ring state remains
     * valid. Retirement must not recycle this PID's slot at generation zero. */
    p[0]=create(e); CHECK(beam_pid_insert(t,&p[0]->identity,p[0])==BEAM_PID_OK);
    p[0]->identity.id=((((UINT64_MAX>>4)&~(Uint)7)<<4)|(p[0]->identity.id&127));
    Eterm last=p[0]->identity.id; CHECK(beam_pid_lookup(t,last)==p[0]); beam_process_destroy(p[0]);
    CHECK(!beam_pid_lookup(t,last));
    for(size_t i=0;i<8;++i) p[i]=create(e);
    for(size_t i=0;i<7;++i) CHECK(beam_pid_insert(t,&p[i]->identity,p[i])==BEAM_PID_OK);
    CHECK(beam_pid_insert(t,&p[7]->identity,p[7])==BEAM_PID_FULL);
    for(size_t i=0;i<8;++i) beam_process_destroy(p[i]);
    CHECK(beam_pid_table_destroy(t)==BEAM_PID_OK && m->live==before);
}
static void permuted_ring(BeamCodeSpace *space,BeamCodeEntry *e)
{
    BeamPidTable *t; CHECK(beam_pid_table_create(space,64,&t)==BEAM_PID_OK);
    Eterm stale[64]={0}; uint32_t random=42;
    for(size_t round=0;round<100;++round) {
        BeamProcess *processes[64];
        for(size_t i=0;i<64;++i) {
            processes[i]=create(e); CHECK(beam_pid_insert(t,&processes[i]->identity,processes[i])==BEAM_PID_OK);
            Eterm id=processes[i]->identity.id;
            if(!round) CHECK(id==(((((i&7)<<3)+(i>>3))<<4)|_TAG_IMMED1_PID));
            CHECK(beam_pid_lookup(t,id)==processes[i]);
            for(size_t j=0;j<64;++j) CHECK(!beam_pid_lookup(t,stale[j]));
        }
        for(size_t left=64;left;--left) {
            random=random*1664525u+1013904223u; size_t index=random%left;
            stale[64-left]=processes[index]->identity.id;
            beam_process_destroy(processes[index]); processes[index]=processes[left-1];
        }
        CHECK(!beam_pid_count(t));
    }
    CHECK(beam_pid_table_destroy(t)==BEAM_PID_OK);
}
static void fun_consumers(BeamCodeSpace *space,BeamCodeModule *module,BeamCodeModule *target_module,Memory *m)
{
    BeamCodeEntry *compare=entry(space,module,"reference_equal",2);
    BeamFunEntry target={.dispatch={.addresses={compare->entry->dispatch.addresses[0]}},
        .module=module->name,.arity=1,.owner=module};
    for(size_t different=0;different<2;++different) {
        BeamProcess *p=create(compare); size_t users=module->users;
        size_t calls=m->calls; m->fail=calls+1;
        CHECK(beam_fun_retain(p,&target)==BEAM_ALLOC_NO_MEMORY && !p->fun_leases && module->users==users);
        m->fail=0; CHECK(beam_fun_retain(p,&target)==BEAM_ALLOC_OK && module->users==users+1);
        unsigned char bytes[65]; memset(bytes,0x6b,sizeof(bytes)); Eterm binary;
        CHECK(beam_bitstring_build(space->domain,&p->off_heap,&p->htop,bytes,520,0,&binary)==BEAM_ALLOC_OK);
        BeamFun *fun=(BeamFun *)p->htop; p->htop+=BEAM_FUN_WORDS+1;
        fun->thing_word=BEAM_FUN_HEADER(1,1); fun->entry.fun=&target; fun->env[0]=binary;
        p->reg[0]=make_boxed((Eterm *)fun);
        size_t words=0; CHECK(beam_flat_size(space->domain,p->reg[0],&words) && words==BEAM_FUN_WORDS+1+BEAM_REFC_BITS_WORDS);
        p->reg[1]=beam_copy_flat(p->reg[0],&p->htop,&p->off_heap);
        CHECK(!is_non_value(p->reg[1]) && beam_fun_free(beam_fun(p->reg[1]))==1);
        if(different) ((BeamFun *)boxed_val(p->reg[1]))->env[0]=make_small(7);
        CHECK(beam_process_has_other_reference(p,binary,NULL)); /* closure environment is an alias */
        m->fail=m->calls+1; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_NO_MEMORY && module->users==users+1);
        m->fail=0; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && module->users==users+1);
        CHECK(beam_fun(p->reg[0])->entry.fun==&target);
        CHECK(finish(p)==BEAM_PROCESS_DONE); BeamBitstringView view;
        CHECK(beam_bitstring_view(beam_process_result(p),&view)); const char *expected=different?"different":"equal";
        CHECK(view.bit_size==strlen(expected)*8 && !memcmp(view.data,expected,strlen(expected)));
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_DONE && !p->fun_leases && module->users==users);
        beam_process_destroy(p);
    }
    beam_code_entry_release(compare);
    BeamCodeEntry *callee=entry(space,target_module,"captured_pair",2);
    BeamFunEntry callable={.dispatch={.addresses={callee->entry->dispatch.addresses[0]}},
        .module=target_module->name,.function=callee->entry->info.mfa.function,
        .arity=1,.owner=target_module};
    beam_code_entry_release(callee); /* only the closure/process lease may pin target code */
    for(size_t badarity=0;badarity<2;++badarity) {
        BeamCodeEntry *invoke=entry(space,module,badarity?"invoke0":"invoke",badarity?1:2);
        BeamProcess *p=create(invoke); CHECK(beam_fun_retain(p,&callable)==BEAM_ALLOC_OK);
        unsigned char bytes[65]; memset(bytes,0x74,sizeof(bytes)); Eterm binary;
        CHECK(beam_bitstring_build(space->domain,&p->off_heap,&p->htop,bytes,520,0,&binary)==BEAM_ALLOC_OK);
        BeamFun *fun=(BeamFun *)p->htop; p->htop+=BEAM_FUN_WORDS+1;
        fun->thing_word=BEAM_FUN_HEADER(1,1); fun->entry.fun=&callable; fun->env[0]=binary;
        p->reg[0]=make_boxed((Eterm *)fun); p->reg[1]=make_small(42);
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY);
        CHECK(beam_code_unload(target_module)==BEAM_CODE_BUSY);
        if(!badarity) {
            for(size_t i=0;i<100 && *p->i!=op_call_bif_W;++i) CHECK(beam_process_run(p,1,128)==BEAM_PROCESS_YIELDED);
            CHECK(*p->i==op_call_bif_W); /* current PC is native; only the saved target continuation pins code */
            while(p->htop<p->stop-S_RESERVED-2) *p->htop++=NIL;
        }
        size_t collected=p->collections;
        CHECK(finish(p)==(badarity?BEAM_PROCESS_EXCEPTION:BEAM_PROCESS_DONE));
        if(!badarity) CHECK(p->collections>collected); /* collection while executing foreign defining code */
        if(badarity) CHECK(beam_process_exception(p)==am_badarity);
        else {
            Eterm *result=tuple_val(beam_process_result(p)); BeamBitstringView view;
            CHECK(arityval(result[0])==3 && result[1]==make_small(42) && beam_is_reference(result[3]));
            CHECK(beam_bitstring_view(result[2],&view) && view.bit_size==520 && !memcmp(view.data,bytes,65));
        }
        CHECK(beam_process_collect(p,0)==p->status); beam_process_destroy(p); beam_code_entry_release(invoke);
    }
    CHECK(!target_module->users);
    BeamCodeEntry *invoke=entry(space,module,"invoke0",1); BeamProcess *p=create(invoke);
    CHECK(finish(p)==BEAM_PROCESS_EXCEPTION && beam_process_exception(p)==am_badfun);
    beam_process_destroy(p); beam_code_entry_release(invoke);
}
static void references(BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    BeamCodeEntry *ref=entry(space,module,"reference",0),*pair=entry(space,module,"reference_pair",0);
    BeamProcess *p=create(pair); uint64_t first=space->reference_counter;
    CHECK(finish(p)==BEAM_PROCESS_DONE); Eterm *tuple=tuple_val(beam_process_result(p));
    CHECK(arityval(tuple[0])==2); const BeamOrdinaryRef *a=beam_reference(tuple[1]),*b=beam_reference(tuple[2]);
    CHECK(a && b && a->num[0]==(first&0x3ffff) && b->num[0]==((first+1)&0x3ffff));
    int equal=-1; CHECK(beam_term_equal(space->domain,tuple[1],tuple[2],&equal)==BEAM_ALLOC_OK && !equal);
    size_t words=0; CHECK(beam_flat_size(space->domain,beam_process_result(p),&words) && words==9);
    BeamCodeEntry *classify=entry(space,module,"reference_classify",1); BeamProcess *consumer=create(classify);
    CHECK(beam_heap_reserve(consumer,words,0)); consumer->reg[0]=beam_copy_flat(tuple[1],&consumer->htop,&consumer->off_heap);
    CHECK(beam_term_equal(space->domain,tuple[1],consumer->reg[0],&equal)==BEAM_ALLOC_OK && equal);
    CHECK(beam_process_collect(p,512)==BEAM_PROCESS_DONE); tuple=tuple_val(beam_process_result(p));
    CHECK(beam_term_equal(space->domain,tuple[1],consumer->reg[0],&equal)==BEAM_ALLOC_OK && equal);
    BeamCodeEntry *compare=entry(space,module,"reference_equal",2);
    for(size_t different=0;different<2;++different) {
        BeamProcess *c=create(compare); CHECK(beam_heap_reserve(c,2*BEAM_REF_WORDS,0));
        c->reg[0]=beam_copy_flat(tuple[1],&c->htop,&c->off_heap);
        c->reg[1]=beam_copy_flat(tuple[1+different],&c->htop,&c->off_heap);
        CHECK(beam_process_collect(c,128)==BEAM_PROCESS_READY && finish(c)==BEAM_PROCESS_DONE);
        BeamBitstringView result; CHECK(beam_bitstring_view(beam_process_result(c),&result));
        const char *expected=different?"different":"equal";
        CHECK(result.bit_size==8*strlen(expected) && !memcmp(result.data,expected,strlen(expected)));
        beam_process_destroy(c);
    }
    beam_code_entry_release(compare);
    CHECK(finish(consumer)==BEAM_PROCESS_DONE); BeamBitstringView view;
    CHECK(beam_bitstring_view(beam_process_result(consumer),&view) && view.bit_size==24 && !memcmp(view.data,"ref",3));
    beam_process_destroy(consumer); beam_process_destroy(p);
    consumer=create(classify); CHECK(finish(consumer)==BEAM_PROCESS_DONE);
    CHECK(beam_bitstring_view(beam_process_result(consumer),&view) && view.bit_size==56);
    beam_process_destroy(consumer); beam_code_entry_release(classify);
    /* Force a moving collection in the actual make_ref trampoline. Failed
     * tospace allocation must not consume the Engine's reference number. */
    for(size_t fail=0;fail<2;++fail) {
        p=create(ref);
        while(p->htop<p->stop-S_RESERVED-2) *p->htop++=NIL;
        uint64_t before=space->reference_counter;
        if(fail) m->fail=m->calls+1;
        CHECK(finish(p)==(fail?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_DONE));
        CHECK(space->reference_counter==before+(fail?0:1));
        if(!fail) CHECK(p->collections && beam_reference(beam_process_result(p)));
        m->fail=0; beam_process_destroy(p);
    }
    const uint64_t boundaries[]={UINT64_C(0x3ffff),UINT64_C(0x40000),UINT64_C(0xffffffff),UINT64_C(0x100000000),UINT64_MAX-1};
    uint64_t saved=space->reference_counter;
    for(size_t i=0;i<5;++i) {
        space->reference_counter=boundaries[i]; p=create(ref); CHECK(finish(p)==BEAM_PROCESS_DONE);
        a=beam_reference(beam_process_result(p));
        CHECK(a->num[0]==(boundaries[i]&0x3ffff) && a->num[1]==((boundaries[i]&0xfffc0000)|1) && a->num[2]==(boundaries[i]>>32));
        beam_process_destroy(p);
    }
    p=create(ref); size_t calls=m->calls; CHECK(finish(p)==BEAM_PROCESS_LIMIT && m->calls==calls);
    CHECK(space->reference_counter==UINT64_MAX && beam_process_exception(p)==THE_NON_VALUE); beam_process_destroy(p);
    space->reference_counter=saved; /* test-only injection; all generated refs destroyed */
    beam_code_entry_release(ref); beam_code_entry_release(pair);
}
static void fun_load_failures(BeamCodeSpace *space,const char *path,Memory *m)
{
    FILE *file=fopen(path,"rb"); CHECK(file && !fseek(file,0,SEEK_END)); long size=ftell(file);
    CHECK(size>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)size);
    CHECK(bytes && fread(bytes,1,(size_t)size,file)==(size_t)size && !fclose(file));
    size_t live=m->live,atoms=beam_atoms_count(space->atoms);
    for(size_t prefix=1;;++prefix) {
        CHECK(prefix<1000); BeamCodeModule *module=NULL; BeamBeamError error;
        m->fail=m->calls+prefix;
        BeamCodeStatus status=beam_code_load(space,bytes,(size_t)size,&module,&error); m->fail=0;
        if(status==BEAM_CODE_OK) { CHECK(beam_code_unload(module)==BEAM_CODE_OK); break; }
        if(status!=BEAM_CODE_NO_MEMORY) fprintf(stderr,"fun prefix=%zu status=%d stage=%s offset=%zu\n",prefix,status,error.stage,error.offset);
        CHECK(status==BEAM_CODE_NO_MEMORY && !module && !space->loading);
        CHECK(m->live==live && beam_atoms_count(space->atoms)==atoms);
    }
    free(bytes);
}
static void fun_guards(BeamCodeSpace *space,BeamCodeModule *module)
{
    const char *factories[]={"factory","closed_factory"};
    const char *guards[]={"is_fun","is_zero","is_arity"};
    for(size_t closed=0;closed<2;++closed) {
        BeamCodeEntry *maker=entry(space,module,factories[closed],1); BeamProcess *source;
        CHECK(beam_process_create_binary(maker,"x",1,64,&source)==BEAM_PROCESS_READY && finish(source)==BEAM_PROCESS_DONE);
        Eterm fun=beam_process_result(source);
        for(size_t test=0;test<3;++test) for(Sint arity=-1;arity<3;++arity) {
            BeamCodeEntry *e=entry(space,module,guards[test],test==2?2:1);
            Eterm args[]={NIL,make_small(arity)}; BeamProcess *probe;
            CHECK(beam_process_create(e,args,test==2?2:1,64,&probe)==BEAM_PROCESS_READY);
            Uint cost=0; CHECK(beam_fun_retain_term(probe,fun,&cost)==BEAM_ALLOC_OK);
            probe->reg[0]=beam_copy_flat(fun,&probe->htop,&probe->off_heap); CHECK(!is_non_value(probe->reg[0]));
            CHECK(finish(probe)==BEAM_PROCESS_DONE);
            int expected=test==0 || (test==1?closed:(arity==(closed?0:1)));
            CHECK(beam_process_result(probe)==(expected?am_true:am_false));
            beam_process_destroy(probe); beam_code_entry_release(e);
        }
        beam_process_destroy(source); beam_code_entry_release(maker);
    }
    /* Native cold positive-big false, negative-big/noninteger badarg flags,
     * and the unsigned hot literal range all remain distinct. */
    BeamProcess *probe; BeamCodeEntry *e=entry(space,module,"is_fun",1);
    CHECK(beam_process_create_binary(e,"not fun",7,64,&probe)==BEAM_PROCESS_READY && finish(probe)==BEAM_PROCESS_DONE);
    CHECK(beam_process_result(probe)==am_false);
    CHECK(beam_heap_reserve(probe,4,1));
    Eterm positive=make_boxed(probe->htop); *probe->htop++=_make_header(1,POS_BIG_SUBTAG); *probe->htop++=UINT64_MAX;
    Eterm negative=make_boxed(probe->htop); *probe->htop++=_make_header(1,NEG_BIG_SUBTAG); *probe->htop++=UINT64_MAX;
    CHECK(beam_fun_test_arity(probe,NIL,positive)==am_false);
    CHECK(is_non_value(beam_fun_test_arity(probe,NIL,negative)) && probe->freason==BEAM_EXC_BADARG);
    CHECK(is_non_value(beam_fun_test_arity(probe,NIL,NIL)));
    beam_process_destroy(probe); beam_code_entry_release(e);
}
static void prepared_children(BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    unsigned char bytes[65]; memset(bytes,0x68,sizeof(bytes));
    for(size_t nested=0;nested<2;++nested) {
        BeamCodeEntry *e=entry(space,module,nested?"process_nested":"process_factory",1);
        BeamProcess *parent,*child;
        CHECK(beam_process_create_binary(e,bytes,65,32,&parent)==BEAM_PROCESS_READY && finish(parent)==BEAM_PROCESS_DONE);
        Eterm closure=beam_process_result(parent),parent_pid=parent->identity.id;
        CHECK(beam_fun(closure) && beam_fun_arity(beam_fun(closure))==0);
        CHECK(!beam_pid_lookup(space->pids,parent_pid));
        size_t live=m->live,members=beam_pid_count(space->pids),users=module->users;
        for(size_t prefix=1;;++prefix) {
            CHECK(prefix<100); m->fail=m->calls+prefix;
            BeamProcessStatus status=beam_process_create_fun(parent,closure,16,&child); m->fail=0;
            if(status==BEAM_PROCESS_READY) break;
            CHECK(status==BEAM_PROCESS_NO_MEMORY && !child);
            CHECK(m->live==live && module->users==users && beam_pid_count(space->pids)==members);
        }
        Eterm child_pid=child->identity.id;
        CHECK(child_pid!=parent_pid && beam_pid_lookup(space->pids,child_pid)==child);
        CHECK(child->current==&child->local_mfa && child->current->arity==beam_fun_free(beam_fun(closure)));
        beam_process_destroy(parent); // only cloned environment/code ownership may survive
        CHECK(beam_process_collect(child,1024)==BEAM_PROCESS_READY);
        CHECK(finish(child)==BEAM_PROCESS_DONE && !beam_pid_lookup(space->pids,child_pid));
        Eterm result=beam_process_result(child); CHECK(is_boxed(result) && is_arity_value(*boxed_val(result)));
        Eterm *tuple=boxed_val(result); CHECK(arityval(tuple[0])==3 && tuple[1]==parent_pid && tuple[2]==child_pid);
        Eterm payload=tuple[3]; if(nested) { CHECK(arityval(*boxed_val(payload))==2); payload=boxed_val(payload)[2]; }
        BeamBitstringView view; CHECK(beam_bitstring_view(payload,&view) && view.bit_size==520 && !memcmp(view.data,bytes,65));
        beam_process_destroy(child); beam_code_entry_release(e);
    }
    BeamCodeEntry *e=entry(space,module,"factory",1); BeamProcess *parent,*child=(void *)1;
    CHECK(beam_process_create_binary(e,bytes,65,32,&parent)==BEAM_PROCESS_READY && finish(parent)==BEAM_PROCESS_DONE);
    size_t live=m->live;
    CHECK(beam_process_create_fun(parent,beam_process_result(parent),32,&child)==BEAM_PROCESS_INVALID && !child && m->live==live);
    CHECK(beam_process_create_fun(parent,NIL,32,&child)==BEAM_PROCESS_INVALID && !child && m->live==live);
    beam_process_destroy(parent); beam_code_entry_release(e);
}
static void message_fragments(BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    unsigned char bytes[65]; memset(bytes,0x7a,sizeof(bytes));
    for(size_t nested=0;nested<2;++nested) {
        BeamCodeEntry *e=entry(space,module,nested?"process_nested":"process_factory",1); BeamProcess *p;
        CHECK(beam_process_create_binary(e,bytes,65,32,&p)==BEAM_PROCESS_READY && finish(p)==BEAM_PROCESS_DONE);
        Eterm closure=beam_process_result(p); BeamMessage *message; Uint cost;
        size_t live=m->live,users=module->users,owners=space->messages;
        for(size_t prefix=1;;++prefix) {
            CHECK(prefix<100); m->fail=m->calls+prefix;
            BeamProcessStatus status=beam_message_create(space,closure,&message,&cost); m->fail=0;
            if(status==BEAM_PROCESS_READY) break;
            CHECK(status==BEAM_PROCESS_NO_MEMORY && !message);
            CHECK(m->live==live && module->users==users && space->messages==owners);
        }
        CHECK(message->m[0]!=closure && message->m[1]==NIL && message->m[2]==NIL);
        CHECK(message->data.heap_frag->alloc_size==message->data.heap_frag->used_size);
        CHECK(module->users==users+1 && space->messages==owners+1);
        CHECK(beam_process_collect(p,1024)==BEAM_PROCESS_DONE);
        beam_process_destroy(p); beam_code_entry_release(e);
        CHECK(beam_code_unload(module)==BEAM_CODE_BUSY); // the fragment, not its producer, pins code
        const BeamFun *copied=beam_fun(message->m[0]); CHECK(copied && copied->entry.fun->owner==module);
        int found=0;
        for(size_t i=0;i<beam_fun_free(copied);++i) {
            Eterm payload=copied->env[i]; const BeamFun *inner=beam_fun(payload);
            if(inner) { CHECK(nested && beam_fun_free(inner)==1); payload=inner->env[0]; }
            BeamBitstringView view;
            if(beam_bitstring_view(payload,&view)) { CHECK(view.bit_size==520 && !memcmp(view.data,bytes,65)); ++found; }
        }
        CHECK(found==1);
        BeamCodeEntry *consumer_entry=entry(space,module,"echo",1); BeamProcess *consumer,*child;
        CHECK(beam_process_create_binary(consumer_entry,bytes,65,32,&consumer)==BEAM_PROCESS_READY);
        CHECK(beam_heap_reserve(consumer,2048,1)); // isolate fallible copy/lease prefixes from moving GC
        CHECK(beam_message_queue_append(&consumer->messages,message)==BEAM_PROCESS_READY);
        Eterm imported; Eterm *before=consumer->htop; size_t current=m->live,used=module->users;
        BeamFunLease *leases=consumer->fun_leases; BeamBinRef *offheap=consumer->off_heap.first;
        for(size_t prefix=1;;++prefix) {
            CHECK(prefix<100); m->fail=m->calls+prefix;
            BeamProcessStatus status=beam_message_peek_owned(consumer,&imported); m->fail=0;
            if(status==BEAM_PROCESS_READY) break;
            CHECK(status==BEAM_PROCESS_NO_MEMORY && is_non_value(imported));
            CHECK(consumer->htop==before && consumer->fun_leases==leases && consumer->off_heap.first==offheap);
            CHECK(m->live==current && module->users==used);
        }
        size_t calls=m->calls; Eterm cached;
        CHECK(beam_message_peek_owned(consumer,&cached)==BEAM_PROCESS_READY && cached==imported && m->calls==calls);
        CHECK(beam_process_collect_live(consumer,4096,0)); // the matching view is an explicit non-X root
        CHECK(beam_message_peek_owned(consumer,&imported)==BEAM_PROCESS_READY && imported==consumer->receive_root);
        consumer->reg[0]=imported;
        beam_message_consume_owned(consumer); CHECK(space->messages==owners && !consumer->receive_message && consumer->receive_root==NIL);
        CHECK(beam_process_collect(consumer,4096)==BEAM_PROCESS_READY); // immutable source is gone
        CHECK(beam_process_create_fun(consumer,consumer->reg[0],16,&child)==BEAM_PROCESS_READY);
        beam_process_destroy(consumer); beam_code_entry_release(consumer_entry);
        CHECK(finish(child)==BEAM_PROCESS_DONE); beam_process_destroy(child);
    }
    BeamMessage *message; Uint cost;
    CHECK(beam_message_create(space,am_true,&message,&cost)==BEAM_PROCESS_READY && !message->data.heap_frag);
    CHECK(message->m[0]==am_true && space->messages==1); beam_message_destroy(message);
    BeamMessageQueue queue; beam_message_queue_init(&queue);
    BeamMessage *nodes[3];
    for(size_t i=0;i<3;++i) {
        CHECK(beam_message_create(space,make_small(i),&nodes[i],&cost)==BEAM_PROCESS_READY);
        CHECK(beam_message_queue_append(&queue,nodes[i])==BEAM_PROCESS_READY);
        CHECK(beam_message_queue_append(&queue,nodes[i])==BEAM_PROCESS_INVALID);
    }
    CHECK(queue.mq_len==3 && queue.last==&nodes[2]->next);
    queue.save=&nodes[0]->next; // preserve first unmatched message
    CHECK(beam_message_queue_take(&queue)==nodes[1]); beam_message_destroy(nodes[1]);
    CHECK(beam_message_queue_take(&queue)==nodes[2] && queue.last==queue.save); beam_message_destroy(nodes[2]);
    CHECK(!beam_message_queue_take(&queue));
    CHECK(beam_message_create(space,make_small(3),&message,&cost)==BEAM_PROCESS_READY);
    CHECK(beam_message_queue_append(&queue,message)==BEAM_PROCESS_READY && *queue.save==message);
    queue.save=&queue.first; CHECK(beam_message_queue_take(&queue)==nodes[0]); beam_message_destroy(nodes[0]);
    CHECK(queue.mq_len==1 && queue.first==message);
    beam_message_queue_clear(&queue); CHECK(!queue.mq_len && !space->messages && queue.last==&queue.first);
    BeamCodeEntry *e=entry(space,module,"echo",1); BeamProcess *receiver; Eterm cached;
    CHECK(beam_process_create_binary(e,bytes,65,32,&receiver)==BEAM_PROCESS_READY);
    CHECK(beam_message_create(space,receiver->reg[0],&message,&cost)==BEAM_PROCESS_READY);
    CHECK(beam_message_queue_append(&receiver->messages,message)==BEAM_PROCESS_READY);
    Eterm marker,reference_words[BEAM_REF_WORDS];
    Eterm reference=beam_reference_write(reference_words,1234);
    CHECK(beam_receive_marker_reserve(receiver,&marker)==BEAM_PROCESS_READY && is_small(marker));
    beam_receive_marker_bind(receiver,marker,reference);
    Eterm retained=receiver->messages.markers->ref[0];
    CHECK(retained!=reference && !memcmp(boxed_val(retained),reference_words,sizeof(reference_words)));
    for(size_t i=0;i<9;++i) CHECK(beam_receive_marker_reserve(receiver,&marker)==BEAM_PROCESS_READY);
    /* The oldest bound marker was reused; stale references leave save unchanged. */
    BeamMessage **saved=receiver->messages.save;
    beam_receive_marker_use(receiver,reference); CHECK(receiver->messages.save==saved);
    beam_receive_marker_bind(receiver,marker,reference);
    beam_receive_marker_use(receiver,reference); CHECK(receiver->messages.save==receiver->messages.last);
    receiver->messages.save=&receiver->messages.first;
    CHECK(beam_process_collect_live(receiver,1024,0));
    CHECK(beam_message_peek_owned(receiver,&cached)==BEAM_PROCESS_READY && !is_non_value(cached));
    beam_message_skip_owned(receiver);
    CHECK(beam_message_peek_owned(receiver,&cached)==BEAM_PROCESS_READY && is_non_value(cached));
    CHECK(beam_message_create(space,make_small(42),&message,&cost)==BEAM_PROCESS_READY);
    CHECK(beam_message_queue_append(&receiver->messages,message)==BEAM_PROCESS_READY);
    CHECK(beam_message_peek_owned(receiver,&cached)==BEAM_PROCESS_READY && cached==make_small(42));
    beam_message_consume_owned(receiver); CHECK(receiver->messages.mq_len==1);
    beam_receive_marker_use(receiver,reference); CHECK(!*receiver->messages.save);
    receiver->messages.save=&receiver->messages.first;
    CHECK(beam_message_peek_owned(receiver,&cached)==BEAM_PROCESS_READY && !is_non_value(cached));
    beam_message_consume_owned(receiver); CHECK(!receiver->messages.mq_len);
    CHECK(beam_message_create(space,make_small(43),&message,&cost)==BEAM_PROCESS_READY);
    CHECK(beam_message_queue_append(&receiver->messages,message)==BEAM_PROCESS_READY);
    beam_receive_marker_use(receiver,reference); CHECK(*receiver->messages.save==message);
    CHECK(beam_message_peek_owned(receiver,&cached)==BEAM_PROCESS_READY && cached==make_small(43));
    beam_receive_marker_clear(receiver,reference);
    beam_process_destroy(receiver); beam_code_entry_release(e); CHECK(!space->messages);
    puts("CORE_MESSAGE_FRAGMENT_OK native_layout=true source_gc_destroy=true independent_fun_code=true allocation_prefix_rollback=true native_queue_cursor=true process_drains_queue=true");
}
static void guest_funs(BeamCodeSpace *space,BeamCodeModule *module,Memory *m)
{
    const char *functions[]={"echo","nested","closed","badarity","factory","closed_factory"};
    unsigned char bytes[65]; memset(bytes,0x63,sizeof(bytes));
    for(size_t i=0;i<6;++i) {
        BeamCodeEntry *e=entry(space,module,functions[i],1); BeamProcess *p;
        CHECK(beam_process_create_binary(e,bytes,sizeof(bytes),32,&p)==BEAM_PROCESS_READY);
        CHECK(finish(p)==(i==3?BEAM_PROCESS_EXCEPTION:BEAM_PROCESS_DONE));
        if(i==3) CHECK(beam_process_exception(p)==am_badarity);
        else if(i>=4) {
            const BeamFun *fun=beam_fun(beam_process_result(p)); CHECK(fun && fun->entry.fun->owner==module);
            CHECK(beam_fun_free(fun)==(i==4?1:0));
            CHECK(beam_code_unload(module)==BEAM_CODE_BUSY);
        } else {
            BeamBitstringView view; CHECK(beam_bitstring_view(beam_process_result(p),&view));
            if(i==2) CHECK(view.bit_size==48 && !memcmp(view.data,"closed",6));
            else CHECK(view.bit_size==520 && !memcmp(view.data,bytes,65));
        }
        CHECK(beam_process_collect(p,0)==p->status); beam_process_destroy(p); beam_code_entry_release(e);
    }
    /* Native constructor and literal producers both acquire leases before
     * publication; inject their first lease allocation and retry from scratch. */
    for(size_t closed=0;closed<2;++closed) {
        BeamCodeEntry *e=entry(space,module,closed?"closed_factory":"factory",1);
        BeamProcess *p; CHECK(beam_process_create_binary(e,bytes,65,64,&p)==BEAM_PROCESS_READY);
        m->fail=m->calls+1; CHECK(finish(p)==BEAM_PROCESS_NO_MEMORY && !p->fun_leases);
        CHECK(beam_process_result(p)==THE_NON_VALUE); m->fail=0; beam_process_destroy(p);
        CHECK(beam_process_create_binary(e,bytes,65,64,&p)==BEAM_PROCESS_READY && finish(p)==BEAM_PROCESS_DONE);
        CHECK(beam_fun(beam_process_result(p))); beam_process_destroy(p); beam_code_entry_release(e);
    }
}
static void match_context_gc(BeamCodeEntry *entry)
{
    unsigned char data[80]; for(size_t i=0;i<sizeof(data);++i) data[i]=(unsigned char)i;
    for(unsigned large=0;large<2;++large) {
        BeamProcess *p=create(entry); size_t bits=(large?sizeof(data):4)*8;
        CHECK(beam_heap_reserve(p,beam_bitstring_heap_words(bits)+BEAM_SUB_BITS_WORDS,0));
        Eterm binary; CHECK(beam_bitstring_build(p->entry_module->space->domain,&p->off_heap,&p->htop,data,bits,0,&binary)==BEAM_ALLOC_OK);
        BeamSubBits *context=beam_bs_start_match(p,binary); context->start=7;
        p->reg[0]=make_boxed((Eterm *)context);
        CHECK(beam_process_collect_live(p,64,1)); context=(BeamSubBits *)boxed_val(p->reg[0]);
        CHECK(beam_is_match_context(context) && context->start==7 && context->end==bits);
        const unsigned char *base=(const unsigned char *)(context->base_flags&~BEAM_SUB_WRITABLE);
        CHECK(!memcmp(base,data,bits/8));
        BeamBitstringView view; CHECK(!beam_bitstring_view(p->reg[0],&view));
        CHECK(beam_process_collect_live(p,64,1)); context=(BeamSubBits *)boxed_val(p->reg[0]);
        base=(const unsigned char *)(context->base_flags&~BEAM_SUB_WRITABLE);
        CHECK(!memcmp(base,data,bits/8) && context->start==7);
        beam_process_destroy(p);
    }
}
int main(int argc,char **argv)
{
    CHECK(beam_instruction_supported(op_self_x) && beam_instruction_supported(op_self_y) && beam_instruction_supported(op_is_pid_fx) && beam_instruction_supported(op_i_make_fun3_Fdtt));
    if(argc==1) { puts("CORE_PID_GATE_OK"); return 0; } CHECK(argc==4);
    Memory m={0}; BeamSystemAllocator allocator={&m,allocate,release}; BeamEngine *engine; BeamCodeSpace *a,*b;
    CHECK(beam_engine_create(&allocator,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&a)==BEAM_CODE_OK && beam_code_space_create(engine,&b)==BEAM_CODE_OK);
    CHECK(beam_code_preload(a)==BEAM_CODE_OK); BeamCodeModule *preloaded=a->modules;
    BeamCodeModule *ma=load(a,argv[1]),*mb=load(b,argv[1]); BeamCodeEntry *ea=entry(a,ma,"identity",0),*eb=entry(b,mb,"identity",0);
    BeamCodeModule *target_module=load(a,argv[2]);
    match_context_gc(ea);
    table(a,ea,&m); permuted_ring(a,ea); references(a,ma,&m); fun_consumers(a,ma,target_module,&m);
    CHECK(beam_code_unload(target_module)==BEAM_CODE_OK);
    BeamProcess *failed=create(ea); size_t before=m.live; m.fail=m.calls+1;
    CHECK(finish(failed)==BEAM_PROCESS_NO_MEMORY && !a->pids && !failed->identity.owner && m.live==before);
    m.fail=0; beam_process_destroy(failed);
    BeamProcess *pa=create(ea),*pb=create(eb);
    CHECK(beam_process_run(pa,1,128)==BEAM_PROCESS_YIELDED && beam_process_run(pb,1,128)==BEAM_PROCESS_YIELDED);
    Eterm pid=pa->reg[0]; CHECK(is_internal_pid(pid) && pid==pa->identity.id);
    CHECK(a->pids!=b->pids && beam_pid_lookup(a->pids,pid)==pa && beam_pid_lookup(b->pids,pb->identity.id)==pb);
    CHECK(beam_pid_remove(b->pids,&pa->identity)==BEAM_PID_INVALID);
    CHECK(finish(pa)==BEAM_PROCESS_DONE && finish(pb)==BEAM_PROCESS_DONE);
    CHECK(!beam_pid_lookup(a->pids,pid) && !beam_pid_lookup(b->pids,pb->identity.id));
    CHECK(beam_process_collect(pa,256)==BEAM_PROCESS_DONE && beam_process_result(pa)==pid);
    beam_process_destroy(pa); CHECK(!beam_pid_lookup(a->pids,pid) && beam_pid_count(a->pids)==0);
    pa=create(ea); CHECK(finish(pa)==BEAM_PROCESS_DONE && beam_process_result(pa)!=pid);
    CHECK(beam_pid_insert(b->pids,&pa->identity,pa)==BEAM_PID_INVALID);
    beam_process_destroy(pa); beam_process_destroy(pb);
    BeamCodeEntry *pair=entry(a,ma,"pair",0); pa=create(pair); CHECK(finish(pa)==BEAM_PROCESS_DONE);
    Eterm *tuple=tuple_val(beam_process_result(pa)); CHECK(arityval(tuple[0])==2 && tuple[1]==pa->identity.id && tuple[2]==tuple[1]);
    CHECK(beam_process_collect(pa,128)==BEAM_PROCESS_DONE); beam_process_destroy(pa); beam_code_entry_release(pair);
    BeamCodeEntry *classify=entry(a,ma,"classify",1); pa=create(ea); CHECK(finish(pa)==BEAM_PROCESS_DONE);
    BeamProcess *consumer=create(classify); consumer->reg[0]=pa->identity.id;
    CHECK(finish(consumer)==BEAM_PROCESS_DONE); BeamBitstringView view; CHECK(beam_bitstring_view(beam_process_result(consumer),&view) && view.bit_size==24 && !memcmp(view.data,"pid",3));
    beam_process_destroy(consumer); beam_process_destroy(pa); consumer=create(classify);
    CHECK(finish(consumer)==BEAM_PROCESS_DONE && beam_bitstring_view(beam_process_result(consumer),&view) && view.bit_size==56 && !memcmp(view.data,"not_pid",7));
    beam_process_destroy(consumer); beam_code_entry_release(classify);
    /* The real self instruction, not just the table API, refuses exhaustion
     * as infrastructure and leaves its destination/exception fields untouched. */
    BeamProcess **held=malloc(1025*sizeof(*held)); CHECK(held);
    for(size_t i=0;i<1025;++i) held[i]=create(ea);
    for(size_t i=0;i<1024;++i) CHECK(beam_process_run(held[i],1,128)==BEAM_PROCESS_YIELDED);
    CHECK(beam_pid_count(a->pids)==1024 && finish(held[1024])==BEAM_PROCESS_LIMIT);
    CHECK(held[1024]->reg[0]==NIL && beam_process_exception(held[1024])==THE_NON_VALUE);
    for(size_t i=0;i<1025;++i) beam_process_destroy(held[i]); free(held); CHECK(!beam_pid_count(a->pids));
    fun_load_failures(a,argv[3],&m);
    BeamCodeModule *fun_module=load(a,argv[3]); guest_funs(a,fun_module,&m); prepared_children(a,fun_module,&m); message_fragments(a,fun_module,&m);
    fun_guards(a,fun_module);
    CHECK(beam_code_unload(fun_module)==BEAM_CODE_OK);
    CHECK(beam_code_unload(preloaded)==BEAM_CODE_OK);
    beam_code_entry_release(ea); beam_code_entry_release(eb);
    CHECK(beam_code_unload(ma)==BEAM_CODE_OK && beam_code_unload(mb)==BEAM_CODE_OK);
    BeamMessage *namespace_root; Uint cost;
    CHECK(beam_message_create(a,am_true,&namespace_root,&cost)==BEAM_PROCESS_READY);
    CHECK(beam_code_space_destroy(a)==BEAM_CODE_BUSY); // even immediate atom words need their namespace
    beam_message_destroy(namespace_root);
    CHECK(beam_code_space_destroy(a)==BEAM_CODE_OK && beam_code_space_destroy(b)==BEAM_CODE_OK && beam_engine_shutdown(engine)==BEAM_ENGINE_OK);
    beam_engine_release(engine); CHECK(!m.live); puts("CORE_PID_OK self_execution=true real_process_directory=true gc=true stale_pid_rejected=true isolated_directories=true oom_retry=true physical_retirement=true"); return 0;
}
