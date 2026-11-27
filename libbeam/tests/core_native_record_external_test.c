// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
#include "process_internal.h"
#include "binary_match.h"
#include <stdio.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#c); exit(1); } } while(0)
typedef struct { Eterm expected; const unsigned char *bytes; size_t size; unsigned calls; } RecordResolver;
static BeamCodeInput resolve_record(void *context,Eterm module)
{
    RecordResolver *resolver=context;
    ++resolver->calls;
    return module==resolver->expected ? (BeamCodeInput){resolver->bytes,resolver->size} : (BeamCodeInput){NULL,0};
}
static unsigned char *file_bytes(const char *path,size_t *size)
{
    FILE *file=fopen(path,"rb"); long length;
    CHECK(file && !fseek(file,0,SEEK_END)); length=ftell(file);
    CHECK(length>0 && !fseek(file,0,SEEK_SET));
    unsigned char *bytes=malloc((size_t)length);
    CHECK(bytes && fread(bytes,1,(size_t)length,file)==(size_t)length && !fclose(file));
    *size=(size_t)length; return bytes;
}
int main(int argc,char **argv)
{
    BeamEngine *engine; BeamCodeSpace *space; BeamCodeModule *public,*external;
    BeamBeamError error; size_t public_size,external_size;
    CHECK(argc==3);
    CHECK(beam_instruction_supported(op_i_create_native_record_jctI) &&
          beam_instruction_supported(op_finish_create_record));
    unsigned char *pub=file_bytes(argv[1],&public_size),*ext=file_bytes(argv[2],&external_size);
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_load(space,pub,public_size,&public,&error)==BEAM_CODE_OK);
    BeamCodeStatus loaded=beam_code_load(space,ext,external_size,&external,&error);
    if(loaded!=BEAM_CODE_OK) fprintf(stderr,"external load status=%d stage=%s offset=%zu\n",loaded,error.stage,error.offset);
    CHECK(loaded==BEAM_CODE_OK);
    size_t external_creates=0,external_reads=0;
    for(size_t i=0;i<external->word_count;++i) {
        external_creates+=external->words[i]==op_i_create_native_record_jctI;
        external_reads+=external->words[i]==op_i_get_record_field_jxcad;
    }
    CHECK(external_creates && external_reads);
    Eterm module,function; BeamCodeEntry *entry; BeamProcess *process;
    Eterm public_name,create_name,one;
    CHECK(beam_atoms_find(space->atoms,"native_record_public",20,&public_name)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"create",6,&create_name)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"one",3,&one)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(space,public_name,create_name,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&one,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    BeamProcessStatus create_status;
    do { create_status=beam_process_run(process,1000,1000); } while(create_status==BEAM_PROCESS_YIELDED);
    CHECK(create_status==BEAM_PROCESS_DONE && is_record(beam_process_result(process)));
    Eterm hash_arg[]={beam_process_result(process)};
    Eterm hash=beam_bif_phash2_1(process,hash_arg,NULL);
    CHECK(is_small(hash) && signed_val(hash)==125246533); /* OTP 29 oracle */
    beam_process_destroy(process);
    CHECK(beam_atoms_find(space->atoms,"native_record_external",22,&module)==BEAM_ATOM_OK);
    CHECK(beam_atoms_find(space->atoms,"entry",5,&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(space,module,function,1,&entry)==BEAM_CODE_OK);
    Eterm args[]={am_true};
    CHECK(beam_process_create(entry,args,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    BeamProcessStatus status;
    do { status=beam_process_run(process,1000,1000); } while(status==BEAM_PROCESS_YIELDED);
    CHECK(status==BEAM_PROCESS_DONE);
    BeamBitstringView result;
    CHECK(beam_bitstring_view(beam_process_result(process),&result) && result.bit_size==16 &&
          !memcmp(result.data,"ok",2));
    beam_process_destroy(process);
    CHECK(beam_atoms_find(space->atoms,"record",6,&function)==BEAM_ATOM_OK);
    Eterm record_args[]={one};
    CHECK(beam_code_entry_acquire(space,module,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,record_args,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    do { status=beam_process_run(process,1000,1000); } while(status==BEAM_PROCESS_YIELDED);
    CHECK(status==BEAM_PROCESS_DONE && is_record(beam_process_result(process)));
    CHECK(beam_code_unload(public)==BEAM_CODE_OK); /* definition and defaults are owned */
    CHECK(beam_process_collect(process,0)==BEAM_PROCESS_DONE);
    Eterm surviving[]={beam_process_result(process)};
    hash=beam_bif_phash2_1(process,surviving,NULL);
    CHECK(is_small(hash) && signed_val(hash)==125246533);
    beam_process_destroy(process);
    CHECK(beam_code_entry_acquire(space,module,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,record_args,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    do { status=beam_process_run(process,1000,1000); } while(status==BEAM_PROCESS_YIELDED);
    CHECK(status==BEAM_PROCESS_EXCEPTION && beam_process_exception(process)==am_badrecord);
    Eterm reason=beam_process_exception_value(process);
    CHECK(is_tuple(reason) && arityval(*tuple_val(reason))==2 &&
          tuple_val(reason)[1]==am_badrecord && is_tuple(tuple_val(reason)[2]));
    beam_process_destroy(process);
    RecordResolver invalid={public_name,pub,3,0};
    CHECK(beam_code_space_set_record_resolver(space,resolve_record,&invalid)==BEAM_CODE_OK);
    CHECK(beam_code_entry_acquire(space,module,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,record_args,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    do { status=beam_process_run(process,1000,1000); } while(status==BEAM_PROCESS_YIELDED);
    CHECK(status==BEAM_PROCESS_EXCEPTION && beam_process_exception(process)==am_badrecord);
    CHECK(invalid.calls==1); /* A failed ensure-loaded attempt is never retried forever. */
    beam_process_destroy(process);
    RecordResolver resolver={public_name,pub,public_size,0};
    CHECK(beam_code_space_set_record_resolver(space,resolve_record,&resolver)==BEAM_CODE_OK);
    CHECK(beam_code_entry_acquire(space,module,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,record_args,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    do { status=beam_process_run(process,1000,1000); } while(status==BEAM_PROCESS_YIELDED);
    CHECK(status==BEAM_PROCESS_DONE && is_record(beam_process_result(process)));
    CHECK(resolver.calls==1); /* missing module -> resolver -> finish_create_record -> retry */
    beam_process_destroy(process);
    CHECK(beam_code_space_set_record_resolver(space,NULL,NULL)==BEAM_CODE_OK);
    public=NULL;
    for(BeamCodeModule *candidate=space->modules;candidate;candidate=candidate->next)
        if(candidate->name==public_name) { public=candidate; break; }
    CHECK(public && beam_code_unload(public)==BEAM_CODE_OK);

    CHECK(beam_code_entry_acquire(space,module,function,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,record_args,1,256,&process)==BEAM_PROCESS_READY);
    beam_code_entry_release(entry);
    ((BeamInstr *)process->i)[0]=op_finish_create_record;
    CHECK(beam_process_run(process,1000,1000)==BEAM_PROCESS_INVALID);
    beam_process_destroy(process);
    CHECK(beam_code_unload(external)==BEAM_CODE_OK);
    CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    free(pub); free(ext);
    puts("CORE_NATIVE_RECORD_EXTERNAL_OK"); return 0;
}
