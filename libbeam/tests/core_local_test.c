/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include <stdio.h>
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
static Eterm atom(BeamCodeSpace *space,const char *name)
{
    Eterm term; CHECK(beam_atoms_find(space->atoms,name,strlen(name),&term)==BEAM_ATOM_OK); return term;
}
static BeamProcess *start(BeamCodeSpace *space,BeamCodeModule *module,const char *function)
{
    unsigned char input[65]; BeamCodeEntry *entry; BeamProcess *process;
    memset(input,0x97,sizeof(input));
    CHECK(beam_code_entry_acquire(space,module->name,atom(space,function),1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create_binary(entry,input,sizeof(input),5,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry); CHECK(beam_code_unload(module)==BEAM_CODE_BUSY); return process;
}
static void binary(Eterm value)
{
    BeamBitstringView view; size_t i;
    CHECK(beam_bitstring_view(value,&view) && !view.bit_offset && view.bit_size==65*8);
    for(i=0;i<65;++i) CHECK(view.data[i]==0x97);
}
static void semantics(BeamCodeSpace *space,BeamCodeModule *module)
{
    const char *functions[]={"identity","gc","tail","pair"}; size_t f,i;
    for(f=0;f<sizeof(functions)/sizeof(functions[0]);++f) {
        BeamProcess *p=start(space,module,functions[f]);
        BeamProcessStatus status=BEAM_PROCESS_READY; size_t before=beam_process_collections(p);
        for(i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i) {
            status=beam_process_run(p,1,4);
            if(status==BEAM_PROCESS_YIELDED) CHECK(beam_process_collect(p,0)==BEAM_PROCESS_YIELDED);
        }
        CHECK(status==BEAM_PROCESS_DONE && beam_process_collections(p)>before);
        if(f==3) {
            Eterm value=beam_process_result(p); CHECK(is_tuple(value) && arityval(*tuple_val(value))==2);
            binary(tuple_val(value)[1]); binary(tuple_val(value)[2]);
        } else binary(beam_process_result(p));
        beam_process_destroy(p);
    }
    {
        BeamProcess *p=start(space,module,"loop"); int private_yield=0;
        for(i=0;i<32;++i) {
            CHECK(beam_process_run(p,1000,4)==BEAM_PROCESS_YIELDED);
            if(p->current==&p->local_mfa) {
                CHECK(p->current->function==atom(space,"again") && p->current->arity==1);
                private_yield=1;
            }
            CHECK(beam_process_collect(p,0)==BEAM_PROCESS_YIELDED);
        }
        CHECK(private_yield); beam_process_destroy(p);
    }
}
static void suspended_frame_failure(BeamCodeSpace *space,BeamCodeModule *module,Memory *memory)
{
    BeamProcess *p=start(space,module,"gc"); size_t i; Eterm *old_heap,saved;
    for(i=0;i<100;++i) {
        BeamBitstringView view;
        CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
        if(p->hend-p->stop>2 && p->stop[0]!=NIL && beam_bitstring_view(p->stop[1],&view)) break;
    }
    CHECK(i<100); old_heap=p->heap; saved=p->stop[1]; memory->fail=memory->calls+1;
    CHECK(beam_process_collect(p,100)==BEAM_PROCESS_NO_MEMORY);
    CHECK(p->heap==old_heap && p->stop[1]==saved && p->status==BEAM_PROCESS_YIELDED);
    memory->fail=0; CHECK(beam_process_collect(p,100)==BEAM_PROCESS_YIELDED);
    for(i=0;i<100 && p->status==BEAM_PROCESS_YIELDED;++i) beam_process_run(p,1,4);
    CHECK(p->status==BEAM_PROCESS_DONE); binary(beam_process_result(p)); beam_process_destroy(p);
}
static uint32_t be32(const unsigned char *p)
{ return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }
static size_t code_offset(const unsigned char *data,size_t size)
{
    size_t pos;
    for(pos=12;pos+8<=size;pos+=8+((be32(data+pos+4)+3u)&~3u))
        if(!memcmp(data+pos,"Code",4)) return pos+8+4+be32(data+pos+8);
    CHECK(0); return 0;
}
static void malformed(BeamEngine *engine,unsigned char *data,size_t size)
{
    BeamCodeSpace *space; BeamBeamProgram *program; BeamBeamError error; const BeamBeamOp *op;
    size_t only=SIZE_MAX,last=SIZE_MAX,base=code_offset(data,size),i;
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_beam_program_prepare(engine->domain,space->atoms,data,size,&program,&error)==BEAM_BEAM_OK);
    for(op=beam_beam_program_ops(program);op;op=op->next) {
        if(op->op==genop_call_only_2 && only==SIZE_MAX) only=base+op->offset;
        if(op->op==genop_call_last_3 && last==SIZE_MAX) last=base+op->offset;
    }
    CHECK(only<size-3 && last<size-4);
    CHECK(data[only+1]==0x10 && data[only+2]==0x45 && data[last+3]==0x10);
    beam_beam_program_destroy(program); CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    for(i=0;i<4;++i) {
        size_t where=i==0?only+1:i==1?only+2:i==2?only:last+3;
        unsigned char saved=data[where],replacement=i==0?0:i==1?0x35:i==2?genop_call_2:0x20;
        BeamCodeModule *module=NULL;
        CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK); data[where]=replacement;
        BeamCodeStatus mutated=beam_code_load(space,data,size,&module,&error);
        CHECK(mutated==BEAM_CODE_FORMAT && !module);
        data[where]=saved;
        CHECK(beam_code_load(space,data,size,&module,&error)==BEAM_CODE_OK);
        CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    }
}
static void failures(BeamEngine *engine,Memory *memory,const unsigned char *data,size_t size)
{
    BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error; size_t i,calls,live,bytes;
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK); calls=memory->calls;
    CHECK(beam_code_load(space,data,size,&module,&error)==BEAM_CODE_OK); calls=memory->calls-calls;
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    for(i=1;i<=calls;++i) {
        CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK); live=memory->live; bytes=memory->bytes;
        memory->fail=memory->calls+i;
        CHECK(beam_code_load(space,data,size,&module,&error)==BEAM_CODE_NO_MEMORY && !module);
        CHECK(memory->live==live && memory->bytes==bytes); memory->fail=0;
        CHECK(beam_code_load(space,data,size,&module,&error)==BEAM_CODE_OK);
        CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    }
    printf("CORE_LOCAL_FAILURES_OK load_prefixes=%zu retry_each=true invalid_call_targets=true\n",calls);
}
int main(int argc,char **argv)
{
    Memory memory={0}; BeamSystemAllocator allocator={&memory,allocate,release};
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error;
    FILE *file; long length; unsigned char *data;
    CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END)); length=ftell(file);
    CHECK(length>0 && length<8*1024*1024 && !fseek(file,0,SEEK_SET));
    data=malloc((size_t)length); CHECK(data && fread(data,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(&allocator,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    { BeamCodeStatus status=beam_code_load(space,data,(size_t)length,&module,&error);
      if(status!=BEAM_CODE_OK) fprintf(stderr,"load status=%d stage=%s offset=%zu\n",status,error.stage,error.offset);
      CHECK(status==BEAM_CODE_OK); }
    semantics(space,module); suspended_frame_failure(space,module,&memory);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    malformed(engine,data,(size_t)length); failures(engine,&memory,data,(size_t)length);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); free(data);
    CHECK(!memory.live && !memory.bytes);
    puts("CORE_LOCAL_EXECUTION_OK local_calls=true private_entry_yields=true y_roots=true forced_gc_each_dispatch=true suspended_frame_oom_retry=true exact_retirement=true");
    return 0;
}
