/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "exception.h"
#include "binary_error.h"
#include "term_compare.h"
#include <stdio.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static const Uint codes[]={BEAM_EXC_ERROR,BEAM_EXC_NORMAL,BEAM_EXC_INTERNAL_ERROR,BEAM_EXC_BADARG,BEAM_EXC_BADARITH,
    BEAM_EXC_BADMATCH,BEAM_EXC_FUNCTION_CLAUSE,BEAM_EXC_CASE_CLAUSE,BEAM_EXC_IF_CLAUSE,BEAM_EXC_UNDEF,
    BEAM_EXC_BADFUN,BEAM_EXC_BADARITY,BEAM_EXC_TIMEOUT_VALUE,BEAM_EXC_NOPROC,BEAM_EXC_NOTALIVE,
    BEAM_EXC_SYSTEM_LIMIT,BEAM_EXC_TRY_CLAUSE,BEAM_EXC_NOTSUP,BEAM_EXC_BADMAP,BEAM_EXC_BADKEY,
    BEAM_EXC_BADRECORD,BEAM_EXC_BADFIELD,BEAM_EXC_NOVALUE};
static const Eterm atoms[]={am_internal_error,am_normal,am_internal_error,am_badarg,am_badarith,
    am_badmatch,am_function_clause,am_case_clause,am_if_clause,am_undef,am_badfun,am_badarity,
    am_timeout_value,am_noproc,am_notalive,am_system_limit,am_try_clause,am_notsup,am_badmap,
    am_badkey,am_badrecord,am_badfield,am_novalue};
static int composite(size_t index)
{
    return index==5 || index==7 || index==10 || index==11 || index==16 || index>=18;
}
static void encodings(void)
{
    for(size_t i=0;i<BEAM_NUMBER_EXIT_CODES;++i) {
        CHECK(beam_exception_code_valid(codes[i]) && BEAM_GET_EXC_INDEX(codes[i])==i);
        CHECK(beam_exception_class(codes[i])==(i==1?am_exit:am_error));
        CHECK(beam_exception_atom(codes[i])==(i?atoms[i]:THE_NON_VALUE));
        for(unsigned flags=0;flags<256;++flags) {
            Uint code=codes[i]|((Uint)flags<<BEAM_EXF_OFFSET);
            CHECK(beam_exception_code_valid(code) && BEAM_GET_EXC_INDEX(code)==i);
        }
    }
    CHECK(beam_exception_class(BEAM_EXC_THROWN)==am_throw);
    const Uint invalid[]={BEAM_EXC_NULL,BEAM_TRAP,BEAM_EXC_BADARG|3,(Uint)1<<63,23u<<BEAM_EXC_OFFSET};
    for(size_t i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
        CHECK(!beam_exception_code_valid(invalid[i]) && is_non_value(beam_exception_atom(invalid[i])) && is_non_value(beam_exception_class(invalid[i])));
    }
}
typedef struct { size_t calls,fail,live; } Memory;
static void *allocate(void *context,size_t size)
{
    Memory *m=context; if(++m->calls==m->fail) return NULL;
    void *p=malloc(size); if(p) ++m->live; return p;
}
static void release(void *context,void *p) { Memory *m=context; CHECK(m->live); --m->live; free(p); }
static BeamCodeEntry *entry(BeamCodeSpace *space,BeamCodeModule *module,const char *name)
{
    Eterm function; BeamCodeEntry *result;
    CHECK(beam_atoms_find(space->atoms,name,strlen(name),&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(space,beam_code_module_name(module),function,1,&result)==BEAM_CODE_OK); return result;
}
static BeamProcess *process(BeamCodeEntry *entry)
{
    unsigned char bytes[65]; memset(bytes,0x57,sizeof(bytes)); BeamProcess *p;
    CHECK(beam_process_create_binary(entry,bytes,sizeof(bytes),32,&p)==BEAM_PROCESS_READY); return p;
}
static BeamProcessStatus run(BeamProcess *p)
{
    BeamProcessStatus status=BEAM_PROCESS_YIELDED; size_t steps=0;
    while(status==BEAM_PROCESS_YIELDED && steps++<1000) status=beam_process_run(p,1,100);
    return status;
}
static void fill(BeamProcess *p,size_t keep)
{
    while((size_t)(p->stop-p->htop)>=keep+2) { p->htop[0]=make_small(0); p->htop[1]=NIL; p->htop+=2; }
}
static void expansion(BeamCodeEntry *identity,Memory *m)
{
    for(size_t i=0;i<BEAM_NUMBER_EXIT_CODES;++i) {
        BeamProcess *p=process(identity); Eterm value=p->reg[0],out=make_small(17); size_t calls=m->calls;
        p->freason=BEAM_EXC_BADARG; p->fvalue=make_small(9); p->heap_reserved=3;
        if(i==2) CHECK(beam_exception_expand(p,codes[i],value,&out)==BEAM_ALLOC_INVALID && out==make_small(17) && m->calls==calls);
        else {
            CHECK(beam_exception_expand(p,codes[i],value,&out)==BEAM_ALLOC_OK);
            if(composite(i)) CHECK(is_tuple(out) && arityval(*boxed_val(out))==2 && boxed_val(out)[1]==atoms[i] && boxed_val(out)[2]==value);
            else CHECK(out==(i?atoms[i]:value) && m->calls==calls);
        }
        CHECK(p->freason==BEAM_EXC_BADARG && p->fvalue==make_small(9) && p->heap_reserved==3);
        beam_process_destroy(p);
    }
    for(unsigned mode=0;mode<2;++mode) {
        BeamProcess *p=process(identity); Eterm out=make_small(17),value=p->reg[0]; size_t before,live;
        p->reg[0]=NIL; p->heap_reserved=3;
        if(mode) { p->freason=BEAM_EXC_CASE_CLAUSE; p->fvalue=make_small(9); }
        fill(p,3); before=p->collections; live=m->live;
        m->fail=m->calls+1;
        BeamAllocStatus status=mode?beam_binary_error_prepare(p,BEAM_BSC_BINARY_ALL,1,BEAM_EXC_BADARG,am_type,value):
                                 beam_exception_expand(p,BEAM_EXC_BADMATCH,value,&out);
        CHECK(status==BEAM_ALLOC_NO_MEMORY && p->freason==(mode?BEAM_EXC_CASE_CLAUSE:BEAM_EXC_NULL) &&
              p->fvalue==(mode?make_small(9):NIL) && out==make_small(17));
        CHECK(p->collections==before && m->live==live && p->construction_root==NIL); m->fail=0;
        status=mode?beam_binary_error_prepare(p,BEAM_BSC_BINARY_ALL,1,BEAM_EXC_BADARG,am_type,value):
                    beam_exception_expand(p,BEAM_EXC_BADMATCH,value,&out);
        CHECK(status==BEAM_ALLOC_OK && p->collections>before && p->heap_reserved==3);
        if(mode) {
            CHECK(p->freason==(BEAM_EXC_BADARG|BEAM_EXF_HAS_EXT_INFO));
            Eterm cause=boxed_val(p->fvalue)[3]; out=boxed_val(cause)[4];
        } else out=boxed_val(out)[2];
        BeamBitstringView view; CHECK(beam_bitstring_view(out,&view) && view.bit_size==520 && view.data[64]==0x57);
        beam_process_destroy(p);
    }
    BeamProcess *p=process(identity); Eterm source=p->reg[0]; size_t calls=m->calls;
    p->freason=BEAM_EXC_CASE_CLAUSE; p->fvalue=source;
    CHECK(beam_binary_error_prepare(p,BEAM_BSC_INTEGER,1,BEAM_EXC_BADARG|BEAM_EXF_HAS_EXT_INFO,am_size,source)==BEAM_ALLOC_INVALID);
    CHECK(m->calls==calls && p->freason==BEAM_EXC_CASE_CLAUSE && p->fvalue==source);
    /* Codes with list/boxed low tags must never be traversed as term roots. */
    const Uint scalar_codes[]={BEAM_EXC_EXIT,BEAM_EXC_THROWN,BEAM_EXC_BADARG|BEAM_EXF_HAS_EXT_INFO};
    for(size_t i=0;i<3;++i) {
        p->freason=scalar_codes[i]; CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY && p->freason==scalar_codes[i]);
        CHECK(p->fvalue==p->reg[0]);
    }
    beam_process_destroy(p);
}
static void actual_errors(BeamCodeSpace *space,BeamCodeModule *module,BeamCodeEntry *identity,Memory *m,int vectors)
{
    const char *names[]={"badmatch","case_clause","function_clause","bif"};
    const Eterm reasons[]={am_badmatch,am_case_clause,am_function_clause,am_badarg};
    for(size_t i=0;i<4;++i) {
        BeamCodeEntry *code=entry(space,module,names[i]); BeamProcess *p=process(code),*peer; Eterm nil=NIL;
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION && beam_process_exception(p)==reasons[i]);
        CHECK(beam_exception_code_valid(p->freason) && (p->freason&BEAM_EXF_SAVETRACE) && p->fvalue==NIL);
        for(size_t x=0;x<MAX_REG;++x) p->reg[x]=NIL;
        CHECK(beam_process_collect(p,0)==BEAM_PROCESS_EXCEPTION); Eterm value=beam_process_exception_value(p);
        if(i<2) {
            CHECK(is_tuple(value) && boxed_val(value)[1]==reasons[i]); BeamBitstringView view;
            CHECK(beam_bitstring_view(boxed_val(value)[2],&view) && view.bit_size==520);
            for(size_t byte=0;byte<65;++byte) CHECK(view.data[byte]==0x57);
            if(vectors) printf("%s:%s:65:87\n",names[i],names[i]);
        } else {
            CHECK(value==reasons[i]); if(vectors) printf("%s:%s\n",names[i],i==2?"function_clause":"badarg");
        }
        CHECK(is_non_value(beam_process_exception_info(p)));
        size_t words; CHECK(beam_flat_size(space->domain,value,&words));
        CHECK(beam_process_create(identity,&nil,1,words+16,&peer)==BEAM_PROCESS_READY);
        peer->reg[0]=beam_copy_flat(value,&peer->htop,&peer->off_heap); CHECK(!is_non_value(peer->reg[0]));
        int equal=0; CHECK(beam_term_equal(space->domain,value,peer->reg[0],&equal)==BEAM_ALLOC_OK && equal);
        beam_process_destroy(p); CHECK(run(peer)==BEAM_PROCESS_DONE && beam_process_collect(peer,0)==BEAM_PROCESS_DONE);
        CHECK(i<2?boxed_val(peer->reg[0])[1]==reasons[i]:peer->reg[0]==reasons[i]); beam_process_destroy(peer);
        if(i<2) {
            p=process(code); size_t steps=0;
            while(p->i[0]!=(i?op_case_end_x:op_badmatch_x) && steps++<100) CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_YIELDED);
            CHECK(steps<100); fill(p,0); size_t live=m->live; m->fail=m->calls+1;
            CHECK(beam_process_run(p,1,100)==BEAM_PROCESS_NO_MEMORY && p->exception_value==NIL && m->live==live);
            CHECK(is_non_value(beam_process_exception(p)) && is_non_value(beam_process_exception_value(p)));
            m->fail=0; beam_process_destroy(p); p=process(code); CHECK(run(p)==BEAM_PROCESS_EXCEPTION); beam_process_destroy(p);
        }
        beam_code_entry_release(code);
    }
    /* Prepared extended data must not leak into a subsequent unrelated error. */
    BeamCodeEntry *bif=entry(space,module,"bif"); BeamProcess *p=process(bif);
    CHECK(beam_binary_error_prepare(p,BEAM_BSC_INTEGER,4,BEAM_EXC_SYSTEM_LIMIT,am_size,p->reg[0])==BEAM_ALLOC_OK);
    CHECK(is_non_value(beam_process_exception_info(p))); p->reg[0]=NIL;
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && p->freason==BEAM_EXC_BADARG && p->fvalue==NIL);
    CHECK(beam_process_exception_value(p)==am_badarg && is_non_value(beam_process_exception_info(p)));
    beam_process_destroy(p); beam_code_entry_release(bif);
}
static void generic_terminal_opcodes(BeamCodeSpace *space,BeamCodeModule *module)
{
    const char *names[]={"badrecord","if_end"};
    const Eterm reasons[]={am_badrecord,am_if_clause};
    for(size_t i=0;i<2;++i) {
        BeamCodeEntry *code=entry(space,module,names[i]); BeamProcess *p=process(code);
        CHECK(run(p)==BEAM_PROCESS_EXCEPTION && beam_process_exception(p)==reasons[i]);
        CHECK(BEAM_GET_EXC_INDEX(p->freason)==(i?BEAM_GET_EXC_INDEX(BEAM_EXC_IF_CLAUSE):BEAM_GET_EXC_INDEX(BEAM_EXC_BADRECORD)));
        Eterm value=beam_process_exception_value(p);
        if(i==0) CHECK(is_tuple(value) && boxed_val(value)[1]==am_badrecord);
        else CHECK(value==am_if_clause);
        beam_process_destroy(p); beam_code_entry_release(code);
    }
}
static void actual_exits(BeamCodeSpace *space,BeamCodeModule *module,BeamCodeEntry *identity)
{
    BeamCodeEntry *code=entry(space,module,"exiting");
    BeamProcess *p=process(code);
    CHECK(run(p)==BEAM_PROCESS_EXCEPTION && beam_exception_class(p->freason)==am_exit);
    for(size_t x=0;x<MAX_REG;++x) p->reg[x]=NIL;
    CHECK(beam_process_collect(p,0)==BEAM_PROCESS_EXCEPTION);
    Eterm reason=beam_process_exception_value(p); BeamBitstringView view;
    CHECK(beam_bitstring_view(reason,&view) && view.bit_size==520);
    for(size_t i=0;i<65;++i) CHECK(view.data[i]==0x57);
    Eterm normal=am_normal;
    BeamProcess *peer; CHECK(beam_process_create(code,&normal,1,32,&peer)==BEAM_PROCESS_READY);
    CHECK(run(peer)==BEAM_PROCESS_EXCEPTION && beam_exception_class(peer->freason)==am_exit);
    CHECK(beam_process_exception_value(peer)==am_normal); beam_process_destroy(peer);
    CHECK(beam_process_create(identity,&normal,1,32,&peer)==BEAM_PROCESS_READY);
    CHECK(run(peer)==BEAM_PROCESS_DONE && beam_process_result(peer)==am_normal);
    beam_process_destroy(peer); beam_process_destroy(p); beam_code_entry_release(code);
}
static void execution(const char *path,int vectors)
{
    FILE *f=fopen(path,"rb"); CHECK(f && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *data=malloc((size_t)size); CHECK(data && fread(data,1,(size_t)size,f)==(size_t)size && !fclose(f));
    Memory m={0}; BeamSystemAllocator callbacks={&m,allocate,release}; BeamEngine *engine; BeamCodeSpace *space;
    BeamCodeModule *module; BeamBeamError error;
    CHECK(beam_engine_create(&callbacks,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,data,(size_t)size,&module,&error)==BEAM_CODE_OK); memset(data,0xa5,(size_t)size); free(data);
    BeamCodeEntry *identity=entry(space,module,"identity"); expansion(identity,&m); actual_errors(space,module,identity,&m,vectors);
    generic_terminal_opcodes(space,module); actual_exits(space,module,identity);
    beam_code_entry_release(identity); CHECK(beam_code_unload(module)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK && beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); CHECK(!m.live);
    if(!vectors) puts("CORE_EXCEPTION_EXECUTION_OK encoded_reasons=true scalar_not_gc_root=true native_expansion=true real_instruction_errors=true error_root_gc=true copied_lifetime=true failure_retry=true binary_info_atomic=true stale_info_cleared=true exact_retirement=true stacktrace=false catch=false");
}
int main(int argc,char **argv)
{
    encodings();
    if(argc==3 && !strcmp(argv[1],"--reference")) { execution(argv[2],1); return 0; }
    if(argc==2) execution(argv[1],0); else CHECK(argc==1);
    puts("CORE_EXCEPTION_CODES_OK native_fields=true classes=3 shorthand_codes=23 invalid_refused=true identities_not_authority=true"); return 0;
}
