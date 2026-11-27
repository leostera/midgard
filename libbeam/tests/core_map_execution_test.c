/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "alloc_internal.h"
#include "work_budget_internal.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static Eterm atom(BeamCodeSpace *space,const char *name)
{
    Eterm value; CHECK(beam_atoms_find(space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK); return value;
}
static BeamProcess *start(BeamCodeSpace *space,BeamCodeModule *module,const char *function)
{
    BeamCodeEntry *entry; BeamProcess *process; Eterm arg=make_small(42);
    CHECK(beam_code_entry_acquire(space,module->name,atom(space,function),1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&arg,1,64,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry); return process;
}
static BeamProcessStatus run(BeamProcess *process)
{
    for(size_t i=0;i<1000 && (process->status==BEAM_PROCESS_READY || process->status==BEAM_PROCESS_YIELDED);++i) {
        beam_process_run(process,1,4);
        if(process->status==BEAM_PROCESS_YIELDED) CHECK(beam_process_collect(process,0)==BEAM_PROCESS_YIELDED);
    }
    return process->status;
}
static void bytes(Eterm term,const char *expected);
static BeamProcessStatus execute(BeamCodeSpace *space,BeamCodeModule *module,const char *function,
                               const char *expected,uint64_t limit,uint64_t *used)
{
    BeamProcess *process=start(space,module,function);
    BeamWorkBudget budget={0}; BeamAllocDomain *domain=space->domain;
    budget.domain=domain; budget.references=1; budget.limit=budget.remaining=limit;
    beam_alloc_domain_begin_operation(domain); beam_work_domain_borrow(domain,&budget);
    for(size_t i=0;i<1000 && (process->status==BEAM_PROCESS_READY || process->status==BEAM_PROCESS_YIELDED);++i) {
        beam_process_run(process,100000,100000);
        if(process->status==BEAM_PROCESS_YIELDED) CHECK(beam_process_collect(process,0)==BEAM_PROCESS_YIELDED);
    }
    BeamProcessStatus status=process->status;
    if(used) *used=limit-budget.remaining;
    if(status==BEAM_PROCESS_DONE && expected) bytes(beam_process_result(process),expected);
    beam_work_domain_borrow(domain,NULL);
    if(domain->failed_work) beam_work_domain_clear_failure(domain);
    beam_alloc_domain_begin_operation(domain);
    beam_process_destroy(process); return status;
}
static void bytes(Eterm term,const char *expected)
{
    BeamBitstringView view; size_t length=strlen(expected);
    CHECK(beam_bitstring_view(term,&view) && !view.bit_offset && view.bit_size==length*8);
    CHECK(!memcmp(view.data,expected,length));
}
static unsigned char *read_file(const char *path,size_t *size)
{
    FILE *file=fopen(path,"rb"); long length; unsigned char *data;
    CHECK(file && !fseek(file,0,SEEK_END) && (length=ftell(file))>0 && length<8*1024*1024);
    CHECK(!fseek(file,0,SEEK_SET)); data=malloc((size_t)length); CHECK(data);
    CHECK(fread(data,1,(size_t)length,file)==(size_t)length && !fclose(file)); *size=(size_t)length; return data;
}
int main(int argc,char **argv)
{
    static const char *functions[]={"new_binary","add_created_binary","update_created_binary","single_created_binary","dynamic_binary"};
    static const char *expected[]={"map-ok","assoc-ok","exact-ok","single-ok","dynamic-ok"};
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error; size_t size;
    CHECK(argc==2); unsigned char *image=read_file(argv[1],&size);
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,image,size,&module,&error)==BEAM_CODE_OK);
    for(size_t i=0;i<sizeof(functions)/sizeof(functions[0]);++i) {
        BeamProcess *process=start(space,module,functions[i]);
        CHECK(run(process)==BEAM_PROCESS_DONE); bytes(beam_process_result(process),expected[i]);
        beam_process_destroy(process);
    }
    for(size_t i=0;i<sizeof(functions)/sizeof(functions[0]);++i) {
        uint64_t used=0,exact_used=0;
        CHECK(execute(space,module,functions[i],expected[i],UINT64_MAX,&used)==BEAM_PROCESS_DONE && used>0);
        CHECK(execute(space,module,functions[i],expected[i],used,&exact_used)==BEAM_PROCESS_DONE && exact_used==used);
        CHECK(execute(space,module,functions[i],NULL,used-1,NULL)==BEAM_PROCESS_WORK_LIMIT);
    }
    BeamProcess *missing=start(space,module,"exact_missing");
    CHECK(run(missing)==BEAM_PROCESS_EXCEPTION);
    CHECK(beam_process_exception(missing)==atom(space,"badkey"));
    beam_process_destroy(missing);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); free(image);
    puts("CORE_MAP_EXECUTION_OK construction=literal,dynamic assoc=true exact=true get=single,multi missing_key=badkey");
    return 0;
}
