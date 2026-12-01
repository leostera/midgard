/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * C-owned, serialized linking/publication. Transforms/emission retain the OTP
 * instruction ABI; this replaces the singleton loader/code-index architecture.
 */
#include "code_internal.h"
#include "native_internal.h"
#include "atoms.h"
#include "alias.h"
#include "md5.h"
#include "pid_table.h"
#include "fun.h"
static int module_imports_denied_nif(const BeamCodeModule *module);
static BeamCodeStatus from_beam(BeamBeamStatus s)
{
    switch(s) {
    case BEAM_BEAM_OK:return BEAM_CODE_OK;
    case BEAM_BEAM_NO_MEMORY:return BEAM_CODE_NO_MEMORY;
    case BEAM_BEAM_LIMIT:return BEAM_CODE_LIMIT;
    case BEAM_BEAM_UNSUPPORTED:return BEAM_CODE_UNSUPPORTED;
    default:return BEAM_CODE_FORMAT;
    }
}
Export *beam_export_find(BeamCodeSpace *space,Eterm module,Eterm function,unsigned arity)
{
    Export *e;
    for(e=space->exports;e;e=e->next)
        if(e->info.mfa.module==module && e->info.mfa.function==function && e->info.mfa.arity==arity) return e;
    return NULL;
}
static Export *lists_reverse_native(LoaderState *st,Eterm module,Eterm function,unsigned arity)
{
    if(arity!=2 || module!=st->space->lists_reverse_bif.module ||
       function!=st->space->lists_reverse_bif.name) return NULL;
    for(size_t i=0;i<BEAM_NATIVE_COUNT;++i) {
        if(st->space->engine->native_ids[i]==BEAM_BIF_LISTS_REVERSE_2) {
            Export *native=&st->space->natives[i];
            native->info.mfa=(BeamMFA){module,function,2};
            return native;
        }
    }
    abort();
}
BeamCodeStatus beam_code_space_create_in_domain(BeamEngine *engine,BeamAllocDomain *domain,BeamCodeSpace **out)
{
    BeamCodeSpace *space;
    void *memory;
    size_t i;
    BeamAtomStatus status;
    static const BeamBeamBytes additional_atoms[]={{(const uint8_t*)"lists",5},{(const uint8_t*)"reverse",7}};
    Eterm additional_terms[2];
    if(!out) return BEAM_CODE_INVALID;
    *out=NULL; if(!engine || !domain) return BEAM_CODE_INVALID;
    if(!beam_engine_is_open(engine)) return BEAM_CODE_CLOSED;
    if(__atomic_load_n(&engine->spaces,__ATOMIC_ACQUIRE)==SIZE_MAX) return BEAM_CODE_LIMIT;
    if(beam_alloc_domain_allocate(domain,sizeof(*space),&memory)!=BEAM_ALLOC_OK) return BEAM_CODE_NO_MEMORY;
    space=memory; memset(space,0,sizeof(*space)); space->engine=engine; space->domain=domain;
    space->node_name=am_Noname;
    status=beam_atoms_create(domain,1048576,&space->atoms);
    if(status!=BEAM_ATOM_OK) { beam_release(domain,space); return status==BEAM_ATOM_NO_MEMORY?BEAM_CODE_NO_MEMORY:BEAM_CODE_LIMIT; }
    status=beam_atoms_intern_names(space->atoms,additional_atoms,2,additional_terms);
    if(status!=BEAM_ATOM_OK) {
        if(beam_atoms_destroy(space->atoms)!=BEAM_ATOM_OK) abort();
        beam_release(domain,space);
        return status==BEAM_ATOM_NO_MEMORY?BEAM_CODE_NO_MEMORY:BEAM_CODE_LIMIT;
    }
    for(i=0;i<BEAM_NATIVE_COUNT;++i) {
        unsigned id=engine->native_ids[i];
        const BifEntry *bif=&engine->bifs[id];
        Export *e=&space->natives[i];
        /* Mutable export/trampoline state is private; implementation metadata
         * and allocation infrastructure are retained from the actual Engine. */
        e->bif_number=(int)id; e->info.op=op_i_func_info_IaaI;
        e->info.mfa=(BeamMFA){bif->module,bif->name,(Uint)bif->arity};
        e->trampoline.op=op_call_bif_W;
        _Static_assert(sizeof(BeamBifFn)==sizeof(BeamInstr),"Native pointer word ABI");
        memcpy(&e->trampoline.address,&bif->f,sizeof(BeamBifFn));
        e->dispatch.addresses[0]=&e->trampoline.op;
        e->next=space->exports; space->exports=e;
    }
    space->lists_reverse_bif=engine->bifs[BEAM_BIF_LISTS_REVERSE_2];
    space->lists_reverse_bif.module=additional_terms[0];
    space->lists_reverse_bif.name=additional_terms[1];
    for(i=0;i<BEAM_NATIVE_COUNT;++i) if(engine->native_ids[i]==BEAM_BIF_LISTS_REVERSE_2) {
        space->natives[i].info.mfa=(BeamMFA){additional_terms[0],additional_terms[1],2};
        break;
    }
    if(i==BEAM_NATIVE_COUNT) abort();
    Export *apply=&space->apply_export;
    apply->bif_number=-1; apply->info.op=op_i_func_info_IaaI;
    apply->info.mfa=(BeamMFA){am_erlang,am_apply,3};
    apply->trampoline.op=op_i_apply_only;
    apply->dispatch.addresses[0]=&apply->trampoline.op;
    apply->next=space->exports; space->exports=apply;
    apply=&space->apply_fun_export;
    apply->bif_number=-1; apply->info.op=op_i_func_info_IaaI;
    apply->info.mfa=(BeamMFA){am_erlang,am_apply,2};
    apply->trampoline.op=op_i_apply_fun_only;
    apply->dispatch.addresses[0]=&apply->trampoline.op;
    apply->next=space->exports; space->exports=apply;
    beam_engine_space_published(engine); *out=space; return BEAM_CODE_OK;
}
BeamCodeStatus beam_code_space_create(BeamEngine *engine,BeamCodeSpace **out)
{ return beam_code_space_create_in_domain(engine,engine?engine->domain:NULL,out); }
BeamCodeStatus beam_code_space_set_record_resolver(BeamCodeSpace *space,BeamRecordModuleResolver resolver,void *context)
{
    if(!space || space->loading) return BEAM_CODE_INVALID;
    space->record_resolver=resolver;
    space->record_resolver_context=context;
    return BEAM_CODE_OK;
}
BeamCodeStatus beam_code_space_destroy(BeamCodeSpace *space)
{
    BeamAllocDomain *domain;
    BeamEngine *engine;
    if(!space) return BEAM_CODE_INVALID;
    if(space->modules || space->loading || space->messages || space->registry || beam_pid_count(space->pids)) return BEAM_CODE_BUSY;
    if(beam_atoms_destroy(space->atoms)!=BEAM_ATOM_OK) return BEAM_CODE_BUSY;
    beam_alias_space_destroy(space);
    if(space->pids && beam_pid_table_destroy(space->pids)!=BEAM_PID_OK) abort();
    beam_code_release_natives(space);
    domain=space->domain; engine=space->engine;
    beam_release(domain,space); beam_engine_space_released(engine); return BEAM_CODE_OK;
}
BeamAtomTable *beam_code_space_atoms(BeamCodeSpace *space) { return space?space->atoms:NULL; }
static Export *local_export(BeamCodeModule *module,Eterm function,unsigned arity)
{
    size_t i;
    for(i=0;i<module->export_count;++i) {
        Export *e=&module->exports[i];
        if(e->info.mfa.function==function && e->info.mfa.arity==arity) return e;
    }
    return NULL;
}
static BeamCodeStatus setup(LoaderState *st)
{
    BeamBeamProgram *p=st->program;
    BeamCodeModule *module=st->module_code;
    const BeamBeamImageInfo *info=beam_beam_image_info(p->image);
    size_t i;
    BeamBeamBytes chunk;
    void *memory;
    /* Records and executable debug instrumentation are not opaque executable
     * capabilities. Ordinary Dbgi/Line/Meta remain passive retained metadata. */
    if(beam_beam_image_chunk(p->image,BEAM_BEAM_ID('D','b','g','B'),&chunk)==BEAM_BEAM_OK && chunk.size) return BEAM_CODE_UNSUPPORTED;
    st->module=module->name=p->file_atoms[1];
    if(module->name==am_erlang && !st->space->preloading) return BEAM_CODE_EXISTS; /* protected native catalog/wrappers */
    module->attributes=p->attributes; module->compile=p->compile;
    st->label_count=info->label_count;
    st->labels=beam_palloc(p,st->label_count,sizeof(*st->labels));
    if(!st->labels) return from_beam(p->error.status);
    module->export_count=info->export_count;
    if(info->export_count) {
        module->exports=beam_palloc(p,info->export_count,sizeof(*module->exports));
        if(!module->exports) return from_beam(p->error.status);
    }
    for(i=0;i<info->export_count;++i) {
        BeamBeamExport e; Export *entry=&module->exports[i]; size_t j;
        if(beam_beam_image_export(p->image,(uint32_t)i,&e)!=BEAM_BEAM_OK) abort();
        entry->info.op=op_i_func_info_IaaI;
        entry->info.mfa=(BeamMFA){module->name,p->file_atoms[e.atom],e.arity};
        entry->owner=module; entry->bif_number=-1;
        for(j=0;j<i;++j) if(module->exports[j].info.mfa.function==entry->info.mfa.function &&
                            module->exports[j].info.mfa.arity==e.arity) return BEAM_CODE_FORMAT;
    }
    st->beam.imports.count=module->import_count=info->import_count;
    module->external_fun_count=p->external_fun_count;
    if(!beam_size_add(module->import_count,module->external_fun_count,&module->dependency_count))
        return BEAM_CODE_LIMIT;
    if(info->import_count) {
        st->beam.imports.entries=beam_palloc(p,info->import_count,sizeof(*st->beam.imports.entries));
        st->bif_imports=beam_palloc(p,info->import_count,sizeof(*st->bif_imports));
        module->imports=beam_palloc(p,info->import_count,sizeof(*module->imports));
        if(!st->beam.imports.entries || !st->bif_imports || !module->imports) return from_beam(p->error.status);
    }
    if(module->dependency_count) {
        size_t bytes;
        if(!beam_size_mul(module->dependency_count,sizeof(*module->dependencies),&bytes)) return BEAM_CODE_LIMIT;
        if(beam_alloc_domain_allocate(st->space->domain,bytes,&memory)!=BEAM_ALLOC_OK) return BEAM_CODE_NO_MEMORY;
        module->dependencies=memory;
        memset(module->dependencies,0,bytes);
    }
    for(i=0;i<info->import_count;++i) {
        BeamBeamImport imp;
        if(beam_beam_image_import(p->image,(uint32_t)i,&imp)!=BEAM_BEAM_OK) abort();
        st->beam.imports.entries[i]=(BeamFile_ImportEntry){p->file_atoms[imp.module],p->file_atoms[imp.function],imp.arity};
    }
    module->fun_count=p->lambda_count;
    if(p->lambda_count) {
        module->funs=beam_palloc(p,p->lambda_count,sizeof(*module->funs));
        st->lambda_literals=beam_palloc(p,p->lambda_count,sizeof(*st->lambda_literals));
        unsigned char *indices=beam_palloc(p,p->lambda_count,1);
        if(!module->funs || !st->lambda_literals || !indices) return from_beam(p->error.status);
        for(i=0;i<p->lambda_count;++i) {
            BeamBeamLambda *lambda=&p->lambdas[i]; BeamFunEntry *entry=&module->funs[i];
            if(indices[lambda->index]) return BEAM_CODE_FORMAT;
            indices[lambda->index]=1;
            entry->module=module->name; /* function: bound with the code, at compile */
            entry->arity=(int)(lambda->arity-lambda->num_free);
            entry->index=(int)lambda->index; entry->old_index=(int)i;
            _Static_assert(sizeof(entry->old_uniq)==sizeof(lambda->old_uniq),"native fun uniq width");
            memcpy(&entry->old_uniq,&lambda->old_uniq,sizeof(entry->old_uniq));
            entry->owner=module; st->lambda_literals[i]=INTPTR_MAX;
        }
    }
    st->ci=(size_t)info->function_count+1;
    return BEAM_CODE_OK;
}
static Export *batch_export_find(BeamCodeModule *const *modules,size_t count,Eterm module,Eterm function,unsigned arity)
{
    size_t i;
    for(i=0;i<count;++i) if(modules[i]->name==module) {
        Export *entry=local_export(modules[i],function,arity);
        if(entry) return entry;
    }
    return NULL;
}
BeamCodeStatus beam_code_resolve_imports(LoaderState *st,BeamCodeModule *const *batch,size_t count)
{
    BeamCodeModule *module=st->module_code;
    size_t i;
    for(i=0;i<module->import_count;++i) {
        BeamFile_ImportEntry *entry=&st->beam.imports.entries[i];
        Export *native=beam_export_find(st->space,entry->module,entry->function,(unsigned)entry->arity);
        Export *override=lists_reverse_native(st,entry->module,entry->function,(unsigned)entry->arity);
        if(override) native=override;
        Export *export=override?override:native && native->bif_number>=0?native:
            entry->module==module->name?local_export(module,entry->function,(unsigned)entry->arity):
            batch_export_find(batch,count,entry->module,entry->function,(unsigned)entry->arity);
        if(!export) export=native;
        if(!export && st->space->preloading && entry->module==am_erlang)
            export=beam_export_find(st->space,entry->module,entry->function,(unsigned)entry->arity);
        if(!export) {
            BeamMissingImport *missing=beam_palloc(st->program,1,sizeof(*missing));
            if(!missing) return from_beam(st->program->error.status);
            memset(missing,0,sizeof(*missing));
            missing->export.bif_number=-1;
            missing->export.info.mfa=(BeamMFA){entry->module,entry->function,entry->arity};
            missing->export.owner=module;
            missing->module=entry->module; missing->function=entry->function;
            missing->arity=entry->arity; missing->op=op_call_error_handler;
            missing->export.dispatch.addresses[0]=&missing->op;
            export=&missing->export;
        }
        if(export->owner && export->owner!=module && export->owner->importers>SIZE_MAX-module->dependency_count)
            return BEAM_CODE_LIMIT;
        module->imports[i]=export;
        module->dependencies[i]=export->owner==module?NULL:export->owner;
        if(override) st->bif_imports[i]=&st->space->lists_reverse_bif;
        else if(export->bif_number>=0) st->bif_imports[i]=&st->space->engine->bifs[export->bif_number];
    }
    {
        BeamExternalFunPatch *patch=st->program->external_funs;
        size_t external_index=0;
        for(;patch;patch=patch->next,++external_index) {
            Export *export;
            if(!is_atom(patch->module) || !is_atom(patch->function) || !is_small(patch->arity) ||
               signed_val(patch->arity)<0 || signed_val(patch->arity)>255) return BEAM_CODE_FORMAT;
            Export *native=beam_export_find(st->space,patch->module,patch->function,(unsigned)signed_val(patch->arity));
            Export *override=lists_reverse_native(st,patch->module,patch->function,(unsigned)signed_val(patch->arity));
            if(override) native=override;
            export=override?override:native && native->bif_number>=0?native:
                patch->module==module->name?local_export(module,patch->function,(unsigned)signed_val(patch->arity)):
                batch_export_find(batch,count,patch->module,patch->function,(unsigned)signed_val(patch->arity));
            if(!export) export=native;
            if(!export) {
                st->program->error.stage="unresolved external fun";
                st->program->error.offset=external_index;
                return BEAM_CODE_UNRESOLVED;
            }
            if(export->owner && export->owner!=module && export->owner->importers>SIZE_MAX-module->dependency_count)
                return BEAM_CODE_LIMIT;
            patch->fun_words[1]=(Eterm)(uintptr_t)export;
            module->dependencies[module->import_count+external_index]=export->owner==module?NULL:export->owner;
        }
        if(external_index!=module->external_fun_count) abort();
    }
    return BEAM_CODE_OK;
}
static BeamCodeStatus validate_batch_importers(BeamCodeSpace *space,BeamCodeModule *const *modules,size_t count)
{
    BeamCodeModule *module;
    size_t i,j;
    for(i=0;i<count;++i) for(j=0;j<modules[i]->dependency_count;++j) {
        BeamCodeModule *owner=modules[i]->dependencies[j];
        if(owner) {
            if(owner->pending_importers==SIZE_MAX) return BEAM_CODE_LIMIT;
            ++owner->pending_importers;
        }
    }
    for(module=space->modules;module;module=module->next)
        if(module->pending_importers>SIZE_MAX-module->importers) return BEAM_CODE_LIMIT;
    for(i=0;i<count;++i)
        if(modules[i]->pending_importers>SIZE_MAX-modules[i]->importers) return BEAM_CODE_LIMIT;
    return BEAM_CODE_OK;
}
static void clear_pending_importers(BeamCodeModule *const *modules,size_t count)
{
    size_t i,j;
    for(i=0;i<count;++i) if(modules[i] && modules[i]->dependencies)
        for(j=0;j<modules[i]->dependency_count;++j)
            if(modules[i]->dependencies[j]) modules[i]->dependencies[j]->pending_importers=0;
}
static void checksum(BeamCodeModule *module)
{
    /* beam_file.c checksum order, including the normalized legacy lambda uniq. */
    const uint32_t ids[]={BEAM_BEAM_ID('A','t','U','8'),BEAM_BEAM_ID('C','o','d','e'),BEAM_BEAM_ID('S','t','r','T'),
        BEAM_BEAM_ID('I','m','p','T'),BEAM_BEAM_ID('E','x','p','T'),BEAM_BEAM_ID('F','u','n','T'),
        BEAM_BEAM_ID('L','i','t','T'),BEAM_BEAM_ID('M','e','t','a'),BEAM_BEAM_ID('R','e','c','s'),BEAM_BEAM_ID('D','b','g','B')};
    erts_md5_state md5; size_t i;
    erts_md5_init(&md5);
    for(i=0;i<sizeof(ids)/sizeof(ids[0]);++i) {
        BeamBeamBytes data;
        if(beam_beam_image_chunk(module->program->image,ids[i],&data)!=BEAM_BEAM_OK || !data.size) continue;
        if(i==5) {
            static const unsigned char zero[4]={0}; size_t pos;
            erts_md5_update(&md5,data.data,4);
            for(pos=4;pos<data.size;pos+=24) {
                erts_md5_update(&md5,data.data+pos,20); erts_md5_update(&md5,zero,4);
            }
        } else erts_md5_update(&md5,data.data,data.size);
    }
    erts_md5_finish(module->md5,&md5);
}
BeamCodeStatus beam_code_prepare_module(BeamCodeModule *module,LoaderState *st)
{
    if(!module || !st || !module->program || !module->space) return BEAM_CODE_INVALID;
    memset(st,0,sizeof(*st));
    st->program=module->program; st->module_code=module; st->space=module->space;
    module->function_count=beam_beam_image_info(st->program->image)->function_count;
    st->program->error.stage="link/admission";
    return setup(st);
}
BeamCodeStatus beam_code_compile_prepared(LoaderState *prepared)
{
    LoaderState *st=prepared;
    BeamCodeModule *module=st->module_code;
    BeamCodeStatus status;
    size_t rewrites=0,i;
    status=beam_verify_program(st); if(status!=BEAM_CODE_OK) return status;
    if(module->activation==BEAM_MODULE_ON_LOAD_DENIED_NIF || module->activation==BEAM_MODULE_NATIVE) {
        size_t words;
        const BeamNativeLibrary *library=module->activation==BEAM_MODULE_NATIVE?
            beam_code_native_library(module->space,module->name):NULL;
        if(!module_imports_denied_nif(module) || !module->export_count ||
           !beam_size_mul(module->export_count,2,&words)) return BEAM_CODE_FORMAT;
        module->words=beam_palloc(st->program,words,sizeof(*module->words));
        if(!module->words) return st->program->error.status==BEAM_BEAM_LIMIT?BEAM_CODE_LIMIT:BEAM_CODE_NO_MEMORY;
        module->word_count=words;
        for(i=0;i<module->export_count;++i) {
            /* An export the library defines calls the host; the others stay
             * unavailable, as in a module whose NIF was denied. */
            const BeamMFA *mfa=&module->exports[i].info.mfa;
            BeamBifFn entry=beam_native_function(library,mfa->function,(unsigned)mfa->arity)?
                beam_bif_native_call:beam_bif_deny_uninitialized_module;
            module->words[2*i]=op_call_bif_W;
            memcpy(&module->words[2*i+1],&entry,sizeof(entry));
            module->exports[i].dispatch.addresses[0]=module->words+2*i;
        }
        beam_program_discard_ops(st->program,1);
        return BEAM_CODE_OK;
    }
    st->genop=st->program->ops;
    while(st->genop) {
        BeamOp *op=st->genop;
        BeamBeamSelection selection;
        if(op->op>=NUM_GENERIC_OPS || op->arity<(unsigned)gen_opc[op->op].arity) return BEAM_CODE_FORMAT;
        st->program->error.offset=op->offset;
        if(gen_opc[op->op].transform) {
            int result;
            st->program->error.stage=gen_opc[op->op].name;
            if(++rewrites>1048576) return BEAM_CODE_LIMIT;
            result=beam_transform(st);
            if(st->status!=BEAM_CODE_OK) return st->status;
            if(result==TE_OK) continue;
            if(result==TE_NO_MEMORY) return from_beam(st->program->error.status);
            if(result==TE_UNSUPPORTED) return BEAM_CODE_UNSUPPORTED;
            if(result!=TE_FAIL) return BEAM_CODE_FORMAT;
        }
        st->program->error.stage="specific selection";
        if(beam_beam_select_specific(op,&selection)!=BEAM_BEAM_OK) return BEAM_CODE_UNSUPPORTED;
        st->specific_op=(int)selection.opcode;
        st->program->error.stage=opc[selection.opcode].name;
        if(selection.opcode!=op_label_L && selection.opcode!=op_line_I && selection.opcode!=op_nif_start &&
           selection.opcode!=op_i_nif_padding &&
           selection.opcode!=op_i_func_info_IaaI && selection.opcode!=op_int_code_end &&
           !beam_instruction_supported(selection.opcode)) return BEAM_CODE_UNSUPPORTED;
        for(i=0;i<op->arity && i<sizeof(selection.r_mask)*CHAR_BIT;++i)
            if(selection.r_mask&(1u<<i)) op->a[i].type=TAG_r;
        status=beam_emit(st,op); if(status!=BEAM_CODE_OK) return status;
        st->genop=op->next; beam_load_free_op(st,op);
    }
    st->program->error.stage="relocation";
    status=beam_finish_emit(st); if(status!=BEAM_CODE_OK) return status;
    for(i=0;i<module->export_count;++i) {
        BeamBeamExport e;
        if(beam_beam_image_export(st->program->image,(uint32_t)i,&e)!=BEAM_BEAM_OK) abort();
        if(!st->labels[e.label].value || st->labels[e.label].value>=st->ci) return BEAM_CODE_FORMAT;
        module->exports[i].dispatch.addresses[0]=st->codev+st->labels[e.label].value;
    }
    checksum(module);
    for(i=0;i<module->fun_count;++i) {
        BeamBeamLambda *lambda=&st->program->lambdas[i]; BeamFunEntry *entry=&module->funs[i];
        size_t address=st->labels[lambda->label].value;
        if(!address || address>=st->ci || (!lambda->num_free && st->lambda_literals[i]==INTPTR_MAX)) return BEAM_CODE_FORMAT;
        entry->dispatch.addresses[0]=st->codev+address;
        /* Decode has bound the name to an atom on both load paths by now; the
         * staged path decodes after setup, the direct one before. */
        entry->function=lambda->function;
        memcpy(entry->uniq,module->md5,sizeof(entry->uniq));
    }
    beam_program_discard_ops(st->program,0);
    return BEAM_CODE_OK;
}
BeamCodeStatus beam_compile_code(BeamCodeModule *module)
{
    LoaderState state;
    BeamCodeStatus status=beam_code_prepare_module(module,&state);
    if(status==BEAM_CODE_OK) status=beam_code_resolve_imports(&state,NULL,0);
    if(status==BEAM_CODE_OK) status=beam_code_compile_prepared(&state);
    return status;
}
static void report_external_fun(BeamBeamProgram *p,BeamLoadReport *report,const BeamAtomTransaction *transaction)
{
    BeamExternalFunPatch *patch=p->external_funs; BeamBeamBytes module,function; size_t index=0;
    while(patch && index++<p->error.offset) patch=patch->next;
    if(!transaction) transaction=p->transaction;
    BeamAtomStatus module_status=patch?(transaction?beam_atoms_transaction_name(transaction,patch->module,&module):
        beam_atoms_name(p->atoms,patch->module,&module)):BEAM_ATOM_INVALID;
    BeamAtomStatus function_status=patch?(transaction?beam_atoms_transaction_name(transaction,patch->function,&function):
        beam_atoms_name(p->atoms,patch->function,&function)):BEAM_ATOM_INVALID;
    if(!patch || module_status!=BEAM_ATOM_OK || function_status!=BEAM_ATOM_OK ||
       module.size>sizeof(report->module) || function.size>sizeof(report->function)) return;
    report->has_import=1; report->arity=(unsigned)signed_val(patch->arity);
    report->module_size=module.size; report->function_size=function.size;
    memcpy(report->module,module.data,module.size); memcpy(report->function,function.data,function.size);
}
static void report_import_index(BeamBeamProgram *p,BeamLoadReport *report,uint32_t index)
{
    BeamBeamImport import; BeamBeamBytes module,function;
    if(beam_beam_image_import(p->image,index,&import)!=BEAM_BEAM_OK ||
       beam_beam_image_atom(p->image,import.module,&module)!=BEAM_BEAM_OK ||
       beam_beam_image_atom(p->image,import.function,&function)!=BEAM_BEAM_OK ||
       module.size>sizeof(report->module) || function.size>sizeof(report->function)) abort();
    report->has_import=1; report->arity=import.arity;
    report->module_size=module.size; report->function_size=function.size;
    memcpy(report->module,module.data,module.size); memcpy(report->function,function.data,function.size);
}
static void report_import(BeamBeamProgram *p,BeamLoadReport *report)
{ report_import_index(p,report,(uint32_t)p->error.offset); }
static void report_unsupported_bif(BeamBeamProgram *p,BeamLoadReport *report)
{
    for(const BeamBeamOp *op=beam_beam_program_ops(p);op;op=op->next) {
        size_t import_index;
        if(op->offset!=p->error.offset) continue;
        if(op->op==genop_i_bif1_body_3 && op->arity==3 && op->a[1].type==TAG_u && op->a[1].val>=0)
            import_index=(Uint)op->a[1].val;
        else if(op->op==genop_gc_bif1_5 && op->arity==5 && op->a[2].type==TAG_u && op->a[2].val>=0)
            import_index=(Uint)op->a[2].val;
        else continue;
        if(import_index<beam_beam_image_info(p->image)->import_count)
            report_import_index(p,report,(uint32_t)import_index);
        return;
    }
}
static BeamCodeStatus load_code(BeamCodeSpace *space,const void *bytes,size_t size,BeamCodeModule **out,BeamBeamError *error,BeamLoadReport *report)
{
    BeamCodeModule *module,*peer;
    BeamBeamProgram *p=NULL;
    BeamBeamStatus status;
    BeamCodeStatus result;
    void *memory;
    size_t i;
    if(error) *error=(BeamBeamError){BEAM_BEAM_INVALID_ARGUMENT,0,"arguments"};
    if(!out) return BEAM_CODE_INVALID;
    *out=NULL;
    if(!space || !bytes || !size) return BEAM_CODE_INVALID;
    if(space->loading) {
        if(error) *error=(BeamBeamError){BEAM_BEAM_UNSUPPORTED,0,"code admission busy"};
        return BEAM_CODE_BUSY;
    }
    space->loading=1;
    status=beam_program_begin(space->domain,space->atoms,bytes,size,&p,error);
    if(status!=BEAM_BEAM_OK) { space->loading=0; return from_beam(status); }
    for(peer=space->modules;peer;peer=peer->next) if(peer->name==p->file_atoms[1]) {
        if(error) *error=(BeamBeamError){BEAM_BEAM_UNSUPPORTED,0,"module already published; hot reload excluded"};
        beam_beam_program_destroy(p); space->loading=0; return BEAM_CODE_EXISTS;
    }
    if(beam_alloc_domain_allocate(space->domain,sizeof(*module),&memory)!=BEAM_ALLOC_OK) {
        beam_beam_program_destroy(p); space->loading=0;
        if(error) *error=(BeamBeamError){BEAM_BEAM_NO_MEMORY,0,"module control"}; return BEAM_CODE_NO_MEMORY;
    }
    module=memory; memset(module,0,sizeof(*module)); module->space=space; module->program=p;
    result=beam_compile_code(module);
    if(result!=BEAM_CODE_OK) {
        if(error) *error=(BeamBeamError){result==BEAM_CODE_NO_MEMORY?BEAM_BEAM_NO_MEMORY:result==BEAM_CODE_LIMIT?BEAM_BEAM_LIMIT:
            result==BEAM_CODE_UNSUPPORTED?BEAM_BEAM_UNSUPPORTED:result==BEAM_CODE_UNRESOLVED?BEAM_BEAM_NOT_FOUND:BEAM_BEAM_BAD_FORMAT,
            p->error.offset,p->error.stage};
        if(result==BEAM_CODE_UNRESOLVED && report && p->error.stage) {
            if(strcmp(p->error.stage,"unresolved import")==0) report_import(p,report);
            else if(strcmp(p->error.stage,"unresolved external fun")==0) report_external_fun(p,report,p->transaction);
        }
        beam_beam_program_destroy(p); beam_release(space->domain,module->dependencies); beam_release(space->domain,module); space->loading=0; return result;
    }
    /* Publication: all allocations, resolution, dispatch admission and fixups
     * succeeded. No fallible work or callback reentry after atom commit. */
    beam_program_commit(p);
    for(i=0;i<module->dependency_count;++i) if(module->dependencies[i]) ++module->dependencies[i]->importers;
    for(i=0;i<module->export_count;++i) { module->exports[i].next=space->exports; space->exports=&module->exports[i]; }
    module->next=space->modules; space->modules=module; module->published=1;
    if(module->literal_fun_use_count) space->has_fun_literals=1;
    space->loading=0; *out=module;
    if(error) *error=(BeamBeamError){BEAM_BEAM_OK,0,"published native BEAM words"};
    return BEAM_CODE_OK;
}
BeamCodeStatus beam_code_load_report(BeamCodeSpace *space,const void *bytes,size_t size,BeamCodeModule **out,BeamBeamError *error,BeamLoadReport *report)
{
    BeamBeamError local_error; BeamCodeStatus status;
    if(!error) error=&local_error;
    if(report) memset(report,0,sizeof(*report));
    status=load_code(space,bytes,size,out,error,report);
    if(report) { report->stage=error->stage; report->offset=error->offset; }
    return status;
}
BeamCodeStatus beam_code_load(BeamCodeSpace *space,const void *bytes,size_t size,BeamCodeModule **out,BeamBeamError *error)
{
    return beam_code_load_report(space,bytes,size,out,error,NULL);
}
static BeamBeamStatus beam_status_for_code(BeamCodeStatus status)
{
    switch(status) {
    case BEAM_CODE_NO_MEMORY:return BEAM_BEAM_NO_MEMORY;
    case BEAM_CODE_LIMIT:return BEAM_BEAM_LIMIT;
    case BEAM_CODE_UNSUPPORTED:case BEAM_CODE_EXISTS:case BEAM_CODE_BUSY:return BEAM_BEAM_UNSUPPORTED;
    case BEAM_CODE_UNRESOLVED:return BEAM_BEAM_NOT_FOUND;
    default:return BEAM_BEAM_BAD_FORMAT;
    }
}
static void batch_error(BeamBeamError *error,BeamLoadReport *report,BeamCodeStatus status,
                        BeamBeamProgram *program,size_t module_index,const BeamAtomTransaction *transaction)
{
    if(error) *error=(BeamBeamError){beam_status_for_code(status),program?program->error.offset:0,
        program&&program->error.stage?program->error.stage:"batch admission"};
    if(report) {
        report->stage=error?error->stage:(program&&program->error.stage?program->error.stage:"batch admission");
        report->offset=error?error->offset:(program?program->error.offset:0);
        if(module_index!=SIZE_MAX) {
            report->has_module_index=1; report->module_index=module_index;
        }
        if(status==BEAM_CODE_UNRESOLVED && program && program->error.stage) {
            if(strcmp(program->error.stage,"unresolved import")==0) report_import(program,report);
            else if(strcmp(program->error.stage,"unresolved external fun")==0) report_external_fun(program,report,transaction);
        } else if(status==BEAM_CODE_UNSUPPORTED && program && program->error.stage &&
                  (strcmp(program->error.stage,"bif1")==0 || strcmp(program->error.stage,"gc_bif1")==0))
            report_unsupported_bif(program,report);
    }
}
static BeamOp *on_load_marker(BeamBeamProgram *program)
{
    for(BeamOp *op=program->ops;op;op=op->next)
        if(op->op<NUM_GENERIC_OPS && strcmp(gen_opc[op->op].name,"on_load")==0) return op;
    return NULL;
}
static int module_imports_denied_nif(const BeamCodeModule *module)
{
    for(size_t i=0;i<module->import_count;++i) {
        const BeamMFA *mfa=&module->imports[i]->info.mfa;
        if(mfa->module==am_erlang && mfa->function==am_load_nif && mfa->arity==2) return 1;
    }
    return 0;
}
static void batch_cleanup(BeamCodeSpace *space,BeamCodeModule **modules,BeamBeamProgram **programs,
                          size_t count)
{
    size_t i;
    clear_pending_importers(modules,count);
    /* Atom identities are private and no destructor needs their names. Drop
     * the staged atom allocations before walking older preparation blocks:
     * domain ownership lookup is linear, so oldest-first teardown makes a
     * large failed batch quadratic in unrelated live allocation records. */
    if(count && programs[0]) {
        beam_atoms_abort(programs[0]->transaction);
        programs[0]->transaction=NULL;
    }
    for(i=count;i>0;--i) if(modules[i-1] && modules[i-1]->dependencies)
        beam_release(space->domain,modules[i-1]->dependencies);
    for(i=count;i>0;--i) {
        if(programs[i-1]) beam_beam_program_destroy(programs[i-1]);
        if(modules[i-1]) beam_release(space->domain,modules[i-1]);
    }
}
BeamCodeStatus beam_code_load_batch(BeamCodeSpace *space,const BeamCodeInput *inputs,size_t count,
                                BeamBeamError *error,BeamLoadReport *report)
{
    return beam_code_load_batch_with_policy(space,inputs,count,BEAM_CODE_ON_LOAD_REJECT,error,report);
}
BeamCodeStatus beam_code_load_batch_with_policy(BeamCodeSpace *space,const BeamCodeInput *inputs,size_t count,
                                BeamCodeOnLoadPolicy policy,BeamBeamError *error,BeamLoadReport *report)
{
    BeamCodeModule **modules=NULL,*peer;
    BeamBeamProgram **programs=NULL;
    LoaderState *states=NULL;
    BeamCodeStatus result=BEAM_CODE_OK;
    BeamBeamError local_error={BEAM_BEAM_INVALID_ARGUMENT,0,"arguments"};
    BeamBeamProgram *failed_program=NULL;
    size_t module_bytes,program_bytes,state_bytes,total_bytes=0,i,j;
    void *memory;
    if(error) *error=local_error;
    if(report) { memset(report,0,sizeof(*report)); report->stage="arguments"; }
    if(!space || !inputs || !count ||
       (policy!=BEAM_CODE_ON_LOAD_REJECT && policy!=BEAM_CODE_ON_LOAD_DEFER_DENIED_NIF)) return BEAM_CODE_INVALID;
    if(count>BEAM_CODE_BATCH_MODULE_LIMIT) {
        if(error) *error=(BeamBeamError){BEAM_BEAM_LIMIT,0,"batch module limit"};
        if(report) report->stage="batch module limit";
        return BEAM_CODE_LIMIT;
    }
    if(space->loading) {
        if(error) *error=(BeamBeamError){BEAM_BEAM_UNSUPPORTED,0,"code admission busy"};
        if(report) report->stage="code admission busy";
        return BEAM_CODE_BUSY;
    }
    for(i=0;i<count;++i) {
        if(!inputs[i].data || !inputs[i].size) return BEAM_CODE_INVALID;
        if(!beam_size_add(total_bytes,inputs[i].size,&total_bytes) || total_bytes>BEAM_CODE_BATCH_BYTES_LIMIT) {
            if(error) *error=(BeamBeamError){BEAM_BEAM_LIMIT,0,"batch byte limit"};
            if(report) report->stage="batch byte limit";
            return BEAM_CODE_LIMIT;
        }
    }
    if(!beam_size_mul(count,sizeof(*modules),&module_bytes) ||
       !beam_size_mul(count,sizeof(*programs),&program_bytes) ||
       !beam_size_mul(count,sizeof(*states),&state_bytes)) {
        if(error) *error=(BeamBeamError){BEAM_BEAM_LIMIT,0,"batch control size"};
        if(report) report->stage="batch control size";
        return BEAM_CODE_LIMIT;
    }
    space->loading=1;
    if(beam_alloc_domain_allocate(space->domain,module_bytes,&memory)!=BEAM_ALLOC_OK) {
        result=BEAM_CODE_NO_MEMORY;
        if(error) *error=(BeamBeamError){BEAM_BEAM_NO_MEMORY,0,"batch module controls"};
        if(report) report->stage="batch module controls";
        goto finished;
    }
    modules=memory; memset(modules,0,module_bytes);
    if(beam_alloc_domain_allocate(space->domain,program_bytes,&memory)!=BEAM_ALLOC_OK) {
        result=BEAM_CODE_NO_MEMORY;
        if(error) *error=(BeamBeamError){BEAM_BEAM_NO_MEMORY,0,"batch program controls"};
        if(report) report->stage="batch program controls";
        goto finished;
    }
    programs=memory; memset(programs,0,program_bytes);
    if(beam_alloc_domain_allocate(space->domain,state_bytes,&memory)!=BEAM_ALLOC_OK) {
        result=BEAM_CODE_NO_MEMORY;
        if(error) *error=(BeamBeamError){BEAM_BEAM_NO_MEMORY,0,"batch loader state"};
        if(report) report->stage="batch loader state";
        goto finished;
    }
    states=memory; memset(states,0,state_bytes);
    for(i=0;i<count;++i) {
        BeamBeamError item_error={BEAM_BEAM_OK,0,"decoded; atoms staged"};
        BeamBeamStatus parse=beam_program_begin_staged(space->domain,space->atoms,inputs[i].data,
            inputs[i].size,&programs[i],&item_error);
        if(parse!=BEAM_BEAM_OK) {
            result=from_beam(parse); failed_program=programs[i];
            if(error) *error=item_error;
            if(report) { report->stage=item_error.stage; report->offset=item_error.offset;
                report->has_module_index=1; report->module_index=i; }
            goto rollback;
        }
        if(beam_alloc_domain_allocate(space->domain,sizeof(*modules[i]),&memory)!=BEAM_ALLOC_OK) {
            result=BEAM_CODE_NO_MEMORY; failed_program=programs[i];
            if(error) *error=(BeamBeamError){BEAM_BEAM_NO_MEMORY,0,"module control"};
            if(report) { report->stage="module control"; report->has_module_index=1; report->module_index=i; }
            goto rollback;
        }
        modules[i]=memory; memset(modules[i],0,sizeof(*modules[i]));
        modules[i]->space=space; modules[i]->program=programs[i];
    }
    result=from_beam(beam_program_bind_batch(programs,count));
    if(result!=BEAM_CODE_OK) { failed_program=programs[0]; batch_error(error,report,result,failed_program,SIZE_MAX,programs[0]->transaction); goto rollback; }
    for(i=0;i<count;++i) {
        modules[i]->name=programs[i]->file_atoms[1];
        if(modules[i]->name==am_erlang && !space->preloading) {
            result=BEAM_CODE_EXISTS; failed_program=programs[i];
            if(error) *error=(BeamBeamError){BEAM_BEAM_UNSUPPORTED,0,"protected native catalog/wrappers"};
            if(report) { report->stage="protected native catalog/wrappers"; report->has_module_index=1; report->module_index=i; }
            goto rollback;
        }
        for(peer=space->modules;peer;peer=peer->next) if(peer->name==modules[i]->name) {
            result=BEAM_CODE_EXISTS; failed_program=programs[i];
            if(error) *error=(BeamBeamError){BEAM_BEAM_UNSUPPORTED,0,"module already published; hot reload excluded"};
            if(report) { report->stage="module already published; hot reload excluded"; report->has_module_index=1; report->module_index=i; }
            goto rollback;
        }
        for(j=0;j<i;++j) if(modules[j]->name==modules[i]->name) {
            result=BEAM_CODE_EXISTS; failed_program=programs[i];
            if(error) *error=(BeamBeamError){BEAM_BEAM_UNSUPPORTED,0,"duplicate module name in batch"};
            if(report) { report->stage="duplicate module name in batch"; report->has_module_index=1; report->module_index=i; }
            goto rollback;
        }
    }
    for(i=0;i<count;++i) {
        BeamBeamStatus parse=beam_program_prepare_staged(programs[i]);
        if(parse!=BEAM_BEAM_OK) { result=from_beam(parse); failed_program=programs[i]; batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback; }
        result=beam_code_prepare_module(modules[i],&states[i]);
        if(result!=BEAM_CODE_OK) { failed_program=programs[i]; batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback; }
    }
    for(i=0;i<count;++i) {
        result=beam_code_resolve_imports(&states[i],modules,count);
        if(result!=BEAM_CODE_OK) { failed_program=programs[i]; batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback; }
    }
    result=validate_batch_importers(space,modules,count);
    if(result!=BEAM_CODE_OK) {
        failed_program=programs[0];
        if(error) *error=(BeamBeamError){BEAM_BEAM_LIMIT,0,"dependency lease count"};
        if(report) report->stage="dependency lease count";
        goto rollback;
    }
    for(i=0;i<count;++i) {
        BeamBeamStatus parse=beam_program_decode_staged(programs[i]);
        if(parse!=BEAM_BEAM_OK) { result=from_beam(parse); failed_program=programs[i]; batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback; }
        BeamOp *marker=on_load_marker(programs[i]);
        if(marker && beam_code_native_library(space,modules[i]->name) && module_imports_denied_nif(modules[i])) {
            /* The host claimed this NIF module: bind it instead of running on_load. */
            modules[i]->activation=BEAM_MODULE_NATIVE;
        } else if(marker) {
            if(policy==BEAM_CODE_ON_LOAD_REJECT) {
                result=BEAM_CODE_UNSUPPORTED; failed_program=programs[i];
                programs[i]->error.stage="on_load"; programs[i]->error.offset=marker->offset;
                batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback;
            }
            modules[i]->activation=BEAM_MODULE_ON_LOAD_DENIED_NIF;
            if(!module_imports_denied_nif(modules[i])) {
                result=BEAM_CODE_UNSUPPORTED; failed_program=programs[i];
                programs[i]->error.stage="on_load policy requires erlang:load_nif/2";
                batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback;
            }
        }
        result=beam_code_compile_prepared(&states[i]);
        if(result!=BEAM_CODE_OK) { failed_program=programs[i]; batch_error(error,report,result,failed_program,i,programs[0]->transaction); goto rollback; }
    }
    /* Atom identities and all code become visible together. From this point
     * through publication, every operation is allocation-free and cannot fail. */
    beam_program_commit(programs[0]);
    for(i=0;i<count;++i) for(j=0;j<modules[i]->dependency_count;++j) {
        BeamCodeModule *owner=modules[i]->dependencies[j];
        if(owner && owner->pending_importers) {
            owner->importers+=owner->pending_importers;
            owner->pending_importers=0;
        }
    }
    for(i=0;i<count;++i) {
        for(j=0;j<modules[i]->export_count;++j) {
            modules[i]->exports[j].next=space->exports; space->exports=&modules[i]->exports[j];
        }
        modules[i]->next=space->modules; space->modules=modules[i]; modules[i]->published=1;
        if(modules[i]->literal_fun_use_count) space->has_fun_literals=1;
    }
    result=BEAM_CODE_OK;
    if(error) *error=(BeamBeamError){BEAM_BEAM_OK,0,"published eager BEAM module batch"};
    if(report) report->stage="published eager BEAM module batch";
    goto finished;
rollback:
    batch_cleanup(space,modules,programs,count);
finished:
    if(states) beam_release(space->domain,states);
    if(programs) beam_release(space->domain,programs);
    if(modules) beam_release(space->domain,modules);
    space->loading=0;
    return result;
}
BeamCodeStatus beam_code_unload(BeamCodeModule *module)
{
    BeamCodeSpace *space; BeamCodeModule **link; Export **entry; size_t i;
    if(!module || !module->published) return BEAM_CODE_INVALID;
    space=module->space;
    if(space->loading || module->users || module->importers) return BEAM_CODE_BUSY;
    for(entry=&space->exports;*entry;) {
        if((*entry)->owner==module) *entry=(*entry)->next; else entry=&(*entry)->next;
    }
    for(link=&space->modules;*link!=module;link=&(*link)->next) if(!*link) abort();
    *link=module->next; module->published=0;
    /* Physical code/literal/metadata retirement precedes dependency release. */
    beam_beam_program_destroy(module->program);
    for(i=0;i<module->dependency_count;++i) if(module->dependencies[i]) {
        if(!module->dependencies[i]->importers) abort(); --module->dependencies[i]->importers;
    }
    beam_release(space->domain,module->dependencies); beam_release(space->domain,module); return BEAM_CODE_OK;
}
BeamCodeStatus beam_code_unload_all(BeamCodeSpace *space)
{
    BeamCodeModule *module,*next;
    Export **link;
    if(!space) return BEAM_CODE_INVALID;
    if(space->loading || space->messages) return BEAM_CODE_BUSY;
    for(module=space->modules;module;module=module->next)
        if(module->users || module->pending_importers) return BEAM_CODE_BUSY;
    for(link=&space->exports;*link;) {
        if((*link)->owner) *link=(*link)->next; else link=&(*link)->next;
    }
    module=space->modules; space->modules=NULL; space->has_fun_literals=0;
    while(module) {
        next=module->next; module->published=0;
        beam_beam_program_destroy(module->program);
        beam_release(space->domain,module->dependencies);
        beam_release(space->domain,module); module=next;
    }
    return BEAM_CODE_OK;
}
BeamCodeStatus beam_code_entry_acquire(BeamCodeSpace *space,Eterm module,Eterm function,unsigned arity,BeamCodeEntry **out)
{
    Export *e; BeamCodeEntry *entry; void *memory;
    if(!out) return BEAM_CODE_INVALID; *out=NULL;
    if(!space || !is_atom(module) || !is_atom(function) || arity>255) return BEAM_CODE_INVALID;
    if(space->loading) return BEAM_CODE_BUSY;
    e=beam_export_find(space,module,function,arity);
    if(!e || !e->owner) return BEAM_CODE_NOT_FOUND;
    if(e->owner->users==SIZE_MAX) return BEAM_CODE_LIMIT;
    if(beam_alloc_domain_allocate(space->domain,sizeof(*entry),&memory)!=BEAM_ALLOC_OK) return BEAM_CODE_NO_MEMORY;
    entry=memory; entry->module=e->owner; entry->entry=e; ++e->owner->users; *out=entry; return BEAM_CODE_OK;
}
void beam_code_entry_release(BeamCodeEntry *entry)
{
    BeamAllocDomain *d; BeamCodeModule *module;
    if(!entry) return;
    module=entry->module; d=module->space->domain;
    beam_release(d,entry);
    if(!module->users) abort(); --module->users;
}
int beam_code_module_ready(const BeamCodeModule *module)
{ return module && module->activation==BEAM_MODULE_ACTIVE; }
const Uint *beam_code_entry_address(const BeamCodeEntry *entry) { return entry?entry->entry->dispatch.addresses[0]:NULL; }
const Uint *beam_code_module_words(const BeamCodeModule *module,size_t *count)
{
    if(count) *count=module?module->word_count:0;
    return module?module->words:NULL;
}
Eterm beam_code_module_name(const BeamCodeModule *module) { return module?module->name:THE_NON_VALUE; }
size_t beam_code_module_function_count(const BeamCodeModule *module)
{ return module?module->function_count:0; }
