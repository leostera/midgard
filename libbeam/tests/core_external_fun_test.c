/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "fun.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static Eterm atom(BeamCodeSpace *space,const char *name)
{
    Eterm value;
    CHECK(beam_atoms_find(space->atoms,name,strlen(name),&value)==BEAM_ATOM_OK);
    return value;
}
static BeamProcess *start(BeamCodeSpace *space,BeamCodeModule *module,const char *name)
{
    BeamCodeEntry *entry=NULL; BeamProcess *process=NULL;
    CHECK(beam_code_entry_acquire(space,module->name,atom(space,name),0,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,NULL,0,5,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    return process;
}
static void run(BeamProcess *process)
{
    BeamProcessStatus status=BEAM_PROCESS_READY;
    for(size_t i=0;i<1000 && (status==BEAM_PROCESS_READY || status==BEAM_PROCESS_YIELDED);++i)
        status=beam_process_run(process,1,100);
    CHECK(status==BEAM_PROCESS_DONE);
}
int main(int argc,char **argv)
{
    FILE *file; long length; unsigned char *bytes;
    BeamEngine *engine=NULL; BeamCodeSpace *space=NULL; BeamCodeModule *module=NULL; BeamBeamError error;
    CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && length<1024*1024 && !fseek(file,0,SEEK_SET));
    bytes=malloc((size_t)length); CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    BeamCodeStatus loaded=beam_code_load(space,bytes,(size_t)length,&module,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"load status=%d stage=%s offset=%zu\n",loaded,error.stage,error.offset);
    CHECK(loaded==BEAM_CODE_OK);
    BeamProcess *made=start(space,module,"make"); run(made);
    Eterm closure=beam_process_result(made); const BeamFun *fun=beam_fun(closure);
    CHECK(fun && beam_fun_is_external(fun) && beam_fun_arity(fun)==0 && beam_fun_free(fun)==0);
    CHECK(fun->entry.exp && fun->entry.exp->info.mfa.module==am_erlang &&
          fun->entry.exp->info.mfa.function==am_self && fun->entry.exp->info.mfa.arity==0);
    CHECK(beam_process_collect(made,0)==BEAM_PROCESS_DONE && beam_fun(beam_process_result(made)));
    beam_process_destroy(made);
    BeamProcess *called=start(space,module,"call"); run(called);
    CHECK(is_pid(beam_process_result(called)));
    beam_process_destroy(called);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    free(bytes); puts("CORE_EXTERNAL_FUN_OK exact_mfa=true gc_rooted=true native_dispatch=true");
    return 0;
}
