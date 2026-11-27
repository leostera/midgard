// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@osteria.io>
#include "process_internal.h"
#include "term_compare.h"
#include "native_record.h"
#include <stdio.h>
#define CHECK(condition) do { if(!(condition)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#condition); exit(1); } } while(0)

int main(int argc,char **argv)
{
    static const BeamInstr field_getters[]={
        op_i_get_local_record_field_jxaad,op_i_get_local_record_field_jyaad,
        op_i_get_record_field_jxcad,op_i_get_record_field_jycad
    };
    static const BeamInstr checks[]={
        op_i_is_native_record_fxaa,op_i_is_native_record_fyaa,
        op_i_is_record_accessible_fx,op_i_is_record_accessible_fy,
        op_i_is_wildcard_record_accessible_fxa,op_i_is_wildcard_record_accessible_fya,
        op_i_get_record_elements_jxI,op_i_get_record_elements_jyI
    };
    FILE *file; long length; unsigned char *beam;
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *module; BeamBeamError error;
    Eterm module_atom,function_atom;
    CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    length=ftell(file); CHECK(length>0 && !fseek(file,0,SEEK_SET));
    beam=malloc((size_t)length); CHECK(beam && fread(beam,1,(size_t)length,file)==(size_t)length && !fclose(file));
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,beam,(size_t)length,&module,&error)==BEAM_CODE_OK);
    CHECK(beam_atoms_find(space->atoms,"native_record_check_opcode",26,&module_atom)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"entry",5,&function_atom)==BEAM_ATOM_OK);

    for(size_t i=0;i<sizeof(checks)/sizeof(checks[0]);++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        CHECK(beam_instruction_supported(checks[i]));
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=checks[i];
        code[1]=2; /* Packed predicates use a zero-offset source and failure edge. */
        code[2]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        beam_process_destroy(process);
        if(checks[i]!=op_i_get_record_elements_jxI && checks[i]!=op_i_get_record_elements_jyI) continue;
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        code=(BeamInstr *)process->i;
        code[0]=checks[i]; code[1]=0;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_INVALID);
        beam_process_destroy(process);
    }

    for(size_t i=0;i<sizeof(field_getters)/sizeof(field_getters[0]);++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        CHECK(beam_instruction_supported(field_getters[i]));
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=field_getters[i]; code[1]=2; code[2]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        beam_process_destroy(process);
        if(i&1) continue; /* A y-source is a stack slot, not the initial CP. */
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        code=(BeamInstr *)process->i;
        code[0]=field_getters[i]; code[1]=0; code[2]=0;
        process->reg[0]=make_small(7);
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_EXCEPTION);
        CHECK(beam_process_exception(process)==am_badrecord);
        beam_process_destroy(process);
    }

    for(size_t i=0;i<2;++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        Eterm low=module_atom<am_true?module_atom:am_true;
        Eterm high=module_atom<am_true?am_true:module_atom;
        BeamRecordField fields[]={
            {low,{TAG_a,(Sint)am_false},0},
            {high,{TAG_a,(Sint)am_true},1}
        };
        BeamRecordDefinition definition={.name=module_atom,.exported=1,.field_count=2,.fields=fields};
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm record=beam_record_create(process,&definition,module_atom,1,0,NULL);
        CHECK(is_record(record)); process->reg[0]=record;
        if(i) { CHECK(process->stop>process->htop+S_RESERVED); *--process->stop=record; }
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=i?op_i_get_record_elements_jyI:op_i_get_record_elements_jxI;
        code[1]=7; code[2]=((BeamInstr)4<<BEAM_WIDE_SHIFT);
        code[3]=low; code[4]=make_loader_x_reg(1);
        code[5]=high; code[6]=make_loader_x_reg(2);
        code[7]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        CHECK(process->reg[1]==am_false && process->reg[2]==am_true);
        beam_process_destroy(process);
    }

    /* A native record's definition and values are GC children, not raw
     * payload. Prove both collector forwarding and message-style flat copy. */
    {
        BeamCodeEntry *entry; BeamProcess *process;
        size_t words; int equal;
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        BeamRecordField field={module_atom,{TAG_a,(Sint)am_true},0};
        BeamRecordDefinition definition={.name=module_atom,.exported=1,.field_count=1,.fields=&field};
        BeamInstr updates[]={module_atom,make_loader_x_reg(0)};
        process->reg[0]=make_small(42);
        Eterm created=beam_record_create(process,&definition,module_atom,1,2,updates);
        CHECK(is_record(created));
        process->reg[0]=created;
        Eterm *record=record_val(created);
        CHECK(beam_flat_size(space->domain,process->reg[0],&words) && words==12);
        CHECK(beam_process_collect_live(process,0,1));
        record=record_val(process->reg[0]);
        CHECK(is_record(process->reg[0]) && is_tuple(record[1]));
        CHECK(beam_record_term_field_count(process->reg[0])==1 &&
              beam_record_term_definition(process->reg[0])->keys[0]==module_atom &&
              is_small(beam_record_term_definition(process->reg[0])->hash) &&
              tuple_val(beam_record_term_definition(process->reg[0])->field_order)[1]==make_small(0) &&
              record[2]==make_small(42));
        CHECK(beam_heap_reserve(process,words,1));
        Eterm *top=process->htop;
        Eterm copied=beam_copy_flat(process->reg[0],&top,&process->off_heap);
        CHECK(!is_non_value(copied) && is_record(copied)); process->htop=top;
        CHECK(beam_term_equal(space->domain,process->reg[0],copied,&equal)==BEAM_ALLOC_OK && equal);
        Eterm lo=module_atom<am_true?module_atom:am_true;
        Eterm hi=module_atom<am_true?am_true:module_atom;
        BeamRecordField reversed[]={
            {lo,{TAG_a,(Sint)am_false},1},
            {hi,{TAG_a,(Sint)am_true},0},
        };
        BeamRecordDefinition two={.name=module_atom,.exported=1,.field_count=2,.fields=reversed};
        Eterm another=beam_record_create(process,&two,module_atom,1,0,NULL);
        CHECK(is_record(another) && beam_record_term_field_count(another)==2);
        const BeamRecordTermDefinition *two_def=beam_record_term_definition(another);
        Eterm *field_order=tuple_val(two_def->field_order);
        CHECK(field_order[1]==make_small(1) && field_order[2]==make_small(0));
        CHECK(two_def->keys[0]==lo && two_def->keys[1]==hi);
        Eterm hash_tuple[]={make_arityval(5),module_atom,module_atom,am_true,hi,lo};
        Eterm hash_args[]={make_tuple(hash_tuple),make_small(UINT64_C(1)<<32)};
        CHECK(two_def->hash==beam_bif_phash2_2(process,hash_args,NULL));
        BeamInstr update[]={module_atom,make_small(99)};
        Eterm updated=beam_record_update(process,process->reg[0],1,2,update);
        CHECK(is_record(updated) && beam_record_instance(updated)->values[0]==make_small(99));
        CHECK(beam_record_instance(process->reg[0])->values[0]==make_small(42));
        BeamInstr wrong[]={am_false,make_small(7)};
        CHECK(is_non_value(beam_record_update(process,process->reg[0],1,2,wrong)) &&
              process->freason==BEAM_EXC_BADFIELD && tuple_val(process->fvalue)[2]==am_false);
        CHECK(is_non_value(beam_record_create(process,&definition,module_atom,1,2,wrong)) &&
              process->freason==BEAM_EXC_BADFIELD && is_tuple(process->fvalue));
        CHECK(tuple_val(process->fvalue)[2]==am_false &&
              tuple_val(tuple_val(process->fvalue)[1])[1]==module_atom);
        field.default_value=(BeamBeamArg){TAG_u,0};
        CHECK(is_non_value(beam_record_create(process,&definition,module_atom,1,0,NULL)) &&
              process->freason==BEAM_EXC_NOVALUE && is_tuple(process->fvalue));
        CHECK(tuple_val(process->fvalue)[2]==module_atom);
        Eterm *literal=malloc(3*sizeof(Eterm)); CHECK(literal);
        literal[0]=make_arityval(2); literal[1]=am_true; literal[2]=make_small(42);
        field.default_value=(BeamBeamArg){TAG_q,(Sint)(make_tuple(literal)|TAG_LITERAL_PTR)};
        Eterm owned=beam_record_create(process,&definition,module_atom,1,0,NULL);
        CHECK(is_record(owned)); process->reg[0]=owned;
        free(literal);
        CHECK(is_tuple(beam_record_instance(owned)->values[0]) &&
              !is_literal_ptr(beam_record_instance(owned)->values[0]));
        CHECK(beam_process_collect_live(process,0,1));
        CHECK(tuple_val(beam_record_instance(process->reg[0])->values[0])[2]==make_small(42));
        beam_process_destroy(process);
    }
    for(size_t i=0;i<2;++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        BeamRecordField field={module_atom,{TAG_a,(Sint)am_true},0};
        BeamRecordDefinition definition={.name=module_atom,.exported=0,.field_count=1,.fields=&field};
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm record=beam_record_create(process,&definition,module_atom,0,0,NULL);
        CHECK(is_record(record)); process->reg[0]=record;
        if(i&1) { CHECK(process->stop>process->htop+S_RESERVED); *--process->stop=record; }
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=checks[i]; code[1]=2; code[2]=module_atom;
        code[3]=module_atom; code[4]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        beam_process_destroy(process);
    }

    for(size_t i=2;i<6;++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        BeamRecordField field={module_atom,{TAG_a,(Sint)am_true},0};
        BeamRecordDefinition definition={.name=module_atom,.exported=i<4,.field_count=1,.fields=&field};
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm record=beam_record_create(process,&definition,module_atom,0,0,NULL);
        CHECK(is_record(record)); process->reg[0]=record;
        if(i&1) { CHECK(process->stop>process->htop+S_RESERVED); *--process->stop=record; }
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=checks[i]; code[1]=2; code[2]=module_atom;
        if(i>=4) code[3]=op_normal_exit;
        else code[2]=op_normal_exit;
        BeamProcessStatus status=beam_process_run(process,10,10);
        CHECK(status==BEAM_PROCESS_DONE);
        beam_process_destroy(process);
    }

    for(size_t i=6;i<8;++i) for(int found=0;found<2;++found) {
        BeamCodeEntry *entry; BeamProcess *process;
        BeamRecordField field={module_atom,{TAG_a,(Sint)am_true},0};
        BeamRecordDefinition definition={.name=module_atom,.exported=0,.field_count=1,.fields=&field};
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm record=beam_record_create(process,&definition,module_atom,0,0,NULL);
        CHECK(is_record(record)); process->reg[0]=record;
        if(i&1) { CHECK(process->stop>process->htop+S_RESERVED); *--process->stop=record; }
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=checks[i]; code[1]=5;
        code[2]=(2ULL<<BEAM_WIDE_SHIFT); /* one key/destination pair, src offset 0 */
        code[3]=found?module_atom:am_false;
        code[4]=make_loader_x_reg(1); code[5]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        CHECK(process->reg[1]==(found?am_true:NIL));
        beam_process_destroy(process);
    }

    for(size_t i=0;i<4;++i) {
        BeamCodeEntry *entry; BeamProcess *process;
        BeamRecordField field={module_atom,{TAG_a,(Sint)am_true},0};
        BeamRecordDefinition definition={.name=module_atom,.exported=1,.field_count=1,.fields=&field};
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm record=beam_record_create(process,&definition,module_atom,0,0,NULL);
        CHECK(is_record(record)); process->reg[0]=record;
        if(i&1) { CHECK(process->stop>process->htop+S_RESERVED); *--process->stop=record; }
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=field_getters[i]; code[1]=0; code[2]=0;
        code[3]=i<2?module_atom:am_Underscore;
        code[4]=module_atom; code[5]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_DONE);
        CHECK(process->reg[0]==am_true);
        beam_process_destroy(process);
    }

    {
        BeamCodeEntry *entry; BeamProcess *process;
        BeamRecordField field={module_atom,{TAG_a,(Sint)am_true},0};
        BeamRecordDefinition definition={.name=module_atom,.exported=0,.field_count=1,.fields=&field};
        CHECK(beam_code_entry_acquire(space,module_atom,function_atom,0,&entry)==BEAM_CODE_OK);
        CHECK(beam_process_create(entry,NULL,0,64,&process)==BEAM_PROCESS_READY);
        beam_code_entry_release(entry);
        Eterm record=beam_record_create(process,&definition,module_atom,0,0,NULL);
        CHECK(is_record(record)); process->reg[0]=record;
        BeamInstr *code=(BeamInstr *)process->i;
        code[0]=op_i_get_local_record_field_jxaad; code[1]=0; code[2]=0;
        code[3]=module_atom; code[4]=am_false; code[5]=op_normal_exit;
        CHECK(beam_process_run(process,10,10)==BEAM_PROCESS_EXCEPTION);
        CHECK(beam_process_exception(process)==am_badfield);
        beam_process_destroy(process);
    }

    CHECK(beam_code_unload(module)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK);
    beam_engine_release(engine);
    free(beam);
    puts("CORE_NATIVE_RECORD_CHECK_OK no_native_record_representation=true accessibility=false elements=false");
    return 0;
}
