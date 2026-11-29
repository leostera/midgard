// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@osteria.io>
#include "process_internal.h"
#include <stdio.h>
#define CHECK(condition) do { if(!(condition)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#condition); exit(1); } } while(0)

int main(int argc,char **argv)
{
    static const BeamInstr trace_returns[]={op_i_return_to_trace,op_return_trace,op_i_call_trace_return};
    static const size_t trace_frame_words[]={1,3,3};
    FILE *file; long length; unsigned char *beam;
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error;
    Eterm module_atom,function_atom;
    CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET));
    beam=malloc((size_t)length); CHECK(beam && fread(beam,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,beam,(size_t)length,&module,&error)==BEAM_CODE_OK);
    CHECK(beam_atoms_find(space->atoms,"system_limit_body_opcode",24,&module_atom)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"entry",5,&function_atom)==BEAM_ATOM_OK);

    for(size_t i=0;i<sizeof(trace_returns)/sizeof(trace_returns[0]);++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        const size_t extra=trace_frame_words[i],frame_words=extra+1;
        CHECK(beam_instruction_supported(trace_returns[i]));
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm *frame=process->hend-(frame_words+1);
        for(size_t word=0;word<frame_words;++word) frame[word]=NIL;
        frame[frame_words]=(Eterm)beam_host_return;
        process->stop=frame;
        process->reg[0]=NIL;
        ((BeamInstr *)process->i)[0]=trace_returns[i];
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        beam_process_destroy(process);
    }

    {
        BeamCodeEntry *entry; BeamProcess *process;
        CHECK(beam_instruction_supported(op_i_line_breakpoint_cleanup));
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm *frame=process->hend-4;
        frame[0]=(Eterm)beam_host_return; /* Handler's return to cleanup. */
        frame[1]=make_small(42);       /* Saved live x(0). */
        frame[2]=(Eterm)beam_host_return; /* Return to interrupted code. */
        frame[3]=(Eterm)beam_host_return;
        process->stop=frame;
        process->reg[0]=NIL;
        ((BeamInstr *)process->i)[0]=op_i_line_breakpoint_cleanup;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        CHECK(process->reg[0]==make_small(42));
        beam_process_destroy(process);
    }

    CHECK(beam_code_unload(module)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK);
    beam_engine_release(engine);
    free(beam);
    puts("CORE_TRACE_RETURN_OK frames=3 tracer_disabled=true");
    return 0;
}
