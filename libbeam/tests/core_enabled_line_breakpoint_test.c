// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@osteria.io>
#include "process_internal.h"
#include <stdio.h>
#define CHECK(condition) do { if(!(condition)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#condition); exit(1); } } while(0)

int main(int argc,char **argv)
{
    FILE *file; long length; unsigned char *beam;
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamCodeEntry *entry;
    BeamProcess *process; BeamBeamError error; Eterm module_atom,function_atom;
    CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET));
    beam=malloc((size_t)length); CHECK(beam && fread(beam,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,beam,(size_t)length,&module,&error)==BEAM_CODE_OK);
    CHECK(beam_atoms_find(space->atoms,"system_limit_body_opcode",24,&module_atom)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"entry",5,&function_atom)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);

    CHECK(beam_instruction_supported(op_i_enabled_line_breakpoint_t));
    BeamInstr *code=(BeamInstr *)process->i;
    code[0]=op_i_enabled_line_breakpoint_t;
    code[1]=0; /* Live is ignored when this isolate has no debugger. */
    code[2]=op_normal_exit;
    CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);

    beam_process_destroy(process);

    CHECK(beam_instruction_supported(op_i_debug_breakpoint));
    CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    ((BeamInstr *)process->i)[0]=op_i_debug_breakpoint;
    CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_EXCEPTION);
    CHECK(beam_process_exception(process)==am_undef);
    beam_process_destroy(process);

    CHECK(beam_instruction_supported(op_i_generic_breakpoint));
    CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    BeamCodeInfo *info=(BeamCodeInfo *)(process->i-5);
    BeamGenericBreakpoint breakpoint={op_normal_exit};
    CHECK(info->op==op_i_func_info_IaaI && !info->breakpoint);
    info->breakpoint=&breakpoint;
    ((BeamInstr *)process->i)[0]=op_i_generic_breakpoint;
    CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
    info->breakpoint=NULL;
    beam_process_destroy(process);

    CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    ((BeamInstr *)process->i)[0]=op_i_generic_breakpoint;
    CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_INVALID);
    beam_process_destroy(process);

    CHECK(beam_code_unload(module)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK);
    beam_engine_release(engine);
    free(beam);
    puts("CORE_ENABLED_LINE_BREAKPOINT_OK no_debugger=true");
    return 0;
}
