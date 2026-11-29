// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
#include "process_internal.h"
#include <stdio.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while(0)
int main(int argc,char **argv)
{
    FILE *file; long length; unsigned char *beam;
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error;
    Eterm module_atom,function_atom;
    CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET));
    beam=malloc((size_t)length);
    CHECK(beam && fread(beam,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,beam,(size_t)length,&module,&error)==BEAM_CODE_OK);
    CHECK(beam_atoms_find(space->atoms,"native_record_check_opcode",26,&module_atom)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"entry",5,&function_atom)==BEAM_ATOM_OK);
    const BeamInstr forms[]={op_call_nif_early,op_call_nif_WWW};
    for(size_t i=0;i<sizeof(forms)/sizeof(*forms);++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        CHECK(beam_instruction_supported(forms[i]));
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=forms[i];
        if(forms[i]==op_call_nif_WWW) {
            code[1]=UINT64_C(0xdeadbeef);
            code[2]=UINT64_C(0xcafebabe);
            code[3]=UINT64_C(0xbaadf00d);
        }
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_EXCEPTION);
        CHECK(beam_process_exception(process)==am_notsup);
        CHECK(beam_exception_class(process->freason)==am_error);
        beam_process_destroy(process);
    }
    BeamCodeEntry *entry; BeamProcess *process;
    CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    BeamInstr *middle=(BeamInstr *)process->i+1;
    middle[0]=op_call_nif_early;
    process->i=middle; /* A NIF patcher may only replace a function entry. */
    CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_INVALID);
    beam_process_destroy(process);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    free(beam);
    puts("CORE_NIF_OPCODE_REFUSAL_OK no_native_call=true guest_exception=true"); return 0;
}
