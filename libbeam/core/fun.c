/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "fun.h"
#include "flatmap.h"
#include "big.h"
#include "binary.h"
#include "atoms.h"
#include <stdio.h>

/* beam_common.c is_function2 and erl_bif_op.c erl_is_function, restricted to
 * owned local funs. The cold guard retains native badarg pending flags; it
 * performs no allocation and cannot conceal an infrastructure failure. */
int beam_fun_is_arity(Eterm value,Uint arity)
{
    const BeamFun *fun=beam_fun(value); return fun && beam_fun_arity(fun)==arity;
}
Eterm beam_fun_test_arity(BeamProcess *p,Eterm value,Eterm argument)
{
    Sint arity;
    if(is_small(argument)) {
        arity=signed_val(argument);
        if(arity<0) goto error;
    } else if(beam_is_big(argument) && (*boxed_val(argument)&_HEADER_SUBTAG_MASK)==POS_BIG_SUBTAG) arity=-1;
    else goto error;
    return beam_fun_is_arity(value,(Uint)arity)?am_true:am_false;
error:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
static int fun_name_is_plain(BeamBeamBytes name,int allow_dot)
{
    for(size_t i=0;i<name.size;++i) {
        unsigned char c=name.data[i];
        if(!((c>='a'&&c<='z') || (c>='A'&&c<='Z') || (c>='0'&&c<='9') ||
             c=='_' || c=='@' || (allow_dot && c=='.'))) return 0;
    }
    return name.size!=0;
}
Eterm beam_bif_fun_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; BeamAllocDomain *domain=p->entry_module->space->domain; p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    const BeamFun *fun=beam_fun(args[0]);
    if(!fun) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    BeamBeamBytes module={0},function={0}; int written;
    if(beam_fun_is_external(fun)) {
        const Export *exported=fun->entry.exp;
        if(!exported || beam_atoms_name(p->entry_module->space->atoms,exported->info.mfa.module,&module)!=BEAM_ATOM_OK ||
           beam_atoms_name(p->entry_module->space->atoms,exported->info.mfa.function,&function)!=BEAM_ATOM_OK) {
            p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE;
        }
        if(!fun_name_is_plain(module,1) || !fun_name_is_plain(function,0)) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    } else {
        const BeamFunEntry *entry=fun->entry.fun;
        if(!entry || beam_atoms_name(p->entry_module->space->atoms,entry->module,&module)!=BEAM_ATOM_OK) {
            p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE;
        }
        if(!fun_name_is_plain(module,1)) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    }
    char text[512];
    if(beam_fun_is_external(fun)) {
        written=snprintf(text,sizeof(text),"fun %.*s:%.*s/%u",(int)module.size,(const char *)module.data,
                         (int)function.size,(const char *)function.data,(unsigned)fun->entry.exp->info.mfa.arity);
    } else {
        const BeamFunEntry *entry=fun->entry.fun;
        written=snprintf(text,sizeof(text),"#Fun<%.*s.%d.%d>",(int)module.size,(const char *)module.data,
                         entry->old_index,entry->old_uniq);
    }
    if(written<0 || (size_t)written>=sizeof(text)) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    if(beam_fun_is_external(fun)) {
        BeamAllocStatus retained=beam_fun_retain_export(p->entry_module->space,&p->fun_leases,
                                                     fun->entry.exp,&p->last_native_cost);
        if(retained!=BEAM_ALLOC_OK) {
            p->status=retained==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
                retained==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:
                retained==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_REFUSED;
            return THE_NON_VALUE;
        }
    }
    size_t words,need,collections=p->collections;
    if(!beam_size_mul((size_t)written,2,&words) || !beam_size_add(words,p->heap_reserved,&need)) {
        p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE;
    }
    if(!beam_work_domain_charge(domain,words)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=words;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm result=NIL;
    for(size_t i=(size_t)written;i>0;--i) {
        p->htop[0]=make_small((unsigned char)text[i-1]); p->htop[1]=result;
        result=make_list(p->htop); p->htop+=2;
    }
    return result;
}
Eterm beam_bif_is_function_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)p; (void)pc; return beam_fun(args[0])?am_true:am_false;
}
Eterm beam_bif_is_function_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; return beam_fun_test_arity(p,args[0],args[1]);
}
static BeamProcessStatus fun_info_allocation_failure(BeamAllocStatus cause)
{
    return cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
        cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
}
Eterm beam_bif_fun_info_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0; BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    const BeamFun *fun=beam_fun(args[0]);
    if(!fun) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    int external=beam_fun_is_external(fun); size_t free_count=external?0:beam_fun_free(fun);
    size_t field_count=external?5:9, words,need;
    if(!beam_size_mul(field_count,5,&words) || !beam_size_add(words,2*free_count,&words) ||
       (!external && !beam_size_add(words,beam_bitstring_heap_words(128),&words)) ||
       !beam_size_add(words,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    uint64_t work=(uint64_t)field_count*5+2*(uint64_t)free_count;
    if(!beam_work_domain_charge(domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=work; size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) { p->status=fun_info_allocation_failure(beam_alloc_domain_failure(domain)); return THE_NON_VALUE; }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    fun=beam_fun(args[0]); external=beam_fun_is_external(fun); const BeamFunEntry *local=external?NULL:fun->entry.fun;
    const Export *export=external?fun->entry.exp:NULL; free_count=local?beam_fun_free(fun):0;
    Eterm keys[9]={am_type,am_env,am_arity,am_name,am_uniq,am_index,am_new_uniq,am_new_index,am_module};
    Eterm values[9]={external?am_external:am_local,NIL,make_small(beam_fun_arity(fun)),
        external?export->info.mfa.function:local->function,
        local?make_small(local->old_uniq):am_undefined,
        local?make_small(local->old_index):am_undefined,
        am_undefined,local?make_small(local->index):am_undefined,
        external?export->info.mfa.module:local->module};
    if(local) {
        for(size_t i=free_count;i>0;--i) {
            p->htop[0]=fun->env[i-1]; p->htop[1]=values[1];
            values[1]=make_list(p->htop); p->htop+=2;
        }
        BeamAllocStatus status=beam_bitstring_build(domain,&p->off_heap,&p->htop,local->uniq,128,0,&values[6]);
        if(status!=BEAM_ALLOC_OK) { p->status=fun_info_allocation_failure(status); return THE_NON_VALUE; }
    }
    Eterm result=NIL;
    for(size_t i=0;i<9;++i) {
        if(values[i]==am_undefined) continue;
        Eterm pair=TUPLE2(p->htop,keys[i],values[i]); p->htop+=3;
        result=CONS(p->htop,pair,result); p->htop+=2;
    }
    return result;
}
Eterm beam_bif_fun_info_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0; BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    const BeamFun *fun=beam_fun(args[0]); Eterm item=args[1];
    if(!fun) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    int external=beam_fun_is_external(fun); const BeamFunEntry *local=external?NULL:fun->entry.fun;
    const Export *export=external?fun->entry.exp:NULL;
    size_t free_count=local?beam_fun_free(fun):0,required=3+2*free_count;
    if(item!=am_type && item!=am_module && item!=am_new_index && item!=am_new_uniq &&
       item!=am_index && item!=am_uniq && item!=am_env && item!=am_refc &&
       item!=am_arity && item!=am_name) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(item==am_new_uniq && local) {
        size_t binary_words=beam_bitstring_heap_words(128);
        if(!binary_words || !beam_size_add(required,binary_words,&required)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    }
    size_t need,collections=p->collections;
    if(!beam_size_add(required,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_heap_reserve(p,need,MAX_REG)) { p->status=fun_info_allocation_failure(beam_alloc_domain_failure(domain)); return THE_NON_VALUE; }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    fun=beam_fun(args[0]); external=beam_fun_is_external(fun); local=external?NULL:fun->entry.fun; export=external?fun->entry.exp:NULL;
    Eterm value=THE_NON_VALUE;
    if(item==am_type) value=external?am_external:am_local;
    else if(item==am_module) value=external?export->info.mfa.module:local->module;
    else if(item==am_name) value=external?export->info.mfa.function:local->function;
    else if(item==am_arity) value=make_small(beam_fun_arity(fun));
    else if(item==am_env) {
        value=NIL;
        for(size_t i=free_count;i>0;--i) {
            if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
            p->last_native_cost++;
            p->htop[0]=fun->env[i-1]; p->htop[1]=value; value=make_list(p->htop); p->htop+=2;
        }
    } else if(item==am_refc) value=external?am_undefined:make_small(1);
    else if(item==am_index) value=local?make_small(local->old_index):am_undefined;
    else if(item==am_uniq) value=local?make_small(local->old_uniq):am_undefined;
    else if(item==am_new_index) value=local?make_small(local->index):am_undefined;
    else if(item==am_new_uniq) {
        if(!local) value=am_undefined;
        else {
            if(!beam_work_domain_charge(domain,sizeof(local->uniq))) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
            p->last_native_cost+=sizeof(local->uniq);
            BeamAllocStatus status=beam_bitstring_build(domain,&p->off_heap,&p->htop,local->uniq,128,0,&value);
            if(status!=BEAM_ALLOC_OK) { p->status=fun_info_allocation_failure(status); return THE_NON_VALUE; }
        }
    }
    if(!beam_work_domain_charge(domain,2)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=2;
    Eterm result=TUPLE2(p->htop,item,value); p->htop+=3; return result;
}
Eterm beam_bif_make_fun_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0; BeamCodeSpace *space=p->entry_module->space;
    if(!beam_work_domain_charge(space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    if(!is_atom(args[0]) || !is_atom(args[1]) || !is_small(args[2]) || signed_val(args[2])<0) {
        p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
    }
    if((Uint)signed_val(args[2])>MAX_ARG) { p->freason=BEAM_EXC_SYSTEM_LIMIT; return THE_NON_VALUE; }
    unsigned arity=(unsigned)signed_val(args[2]); Export *export=NULL;
    for(Export *candidate=space->exports;candidate;candidate=candidate->next) {
        if(!beam_work_domain_charge(space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost;
        if(candidate->info.mfa.module==args[0] && candidate->info.mfa.function==args[1] &&
           (unsigned)candidate->info.mfa.arity==arity) { export=candidate; break; }
    }
    if(!export) { p->freason=BEAM_EXC_UNDEF; return THE_NON_VALUE; }
    size_t need;
    if(!beam_size_add(BEAM_FUN_WORDS,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(space->domain,BEAM_FUN_WORDS)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=BEAM_FUN_WORDS;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) { p->status=fun_info_allocation_failure(beam_alloc_domain_failure(space->domain)); return THE_NON_VALUE; }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    BeamAllocStatus retained=beam_fun_retain_export(space,&p->fun_leases,export,&p->last_native_cost);
    if(retained!=BEAM_ALLOC_OK) { p->status=fun_info_allocation_failure(retained); return THE_NON_VALUE; }
    BeamFun *fun=(BeamFun *)p->htop;
    fun->thing_word=BEAM_FUN_HEADER(arity,0)|((Uint)1<<BEAM_FUN_KIND_SHIFT);
    fun->entry.exp=export; p->htop+=BEAM_FUN_WORDS;
    return make_boxed((const Eterm *)fun);
}
Eterm beam_bif_fun_info_mfa_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0; BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    const BeamFun *fun=beam_fun(args[0]);
    if(!fun) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    size_t need;
    if(!beam_size_add(4,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) { p->status=fun_info_allocation_failure(beam_alloc_domain_failure(domain)); return THE_NON_VALUE; }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    fun=beam_fun(args[0]); Eterm module,function;
    if(beam_fun_is_external(fun)) { module=fun->entry.exp->info.mfa.module; function=fun->entry.exp->info.mfa.function; }
    else { module=fun->entry.fun->module; function=fun->entry.fun->function; }
    if(!beam_work_domain_charge(domain,4)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=4;
    Eterm result=TUPLE3(p->htop,module,function,make_small(beam_fun_arity(fun)));
    p->htop+=4; return result;
}
static BeamAllocStatus retain(BeamCodeSpace *space,BeamFunLease **leases,const BeamFunEntry *entry)
{
    if(!space || !leases || !entry || !entry->owner || entry->owner->space!=space ||
       !entry->owner->published || !entry->dispatch.addresses[0] || entry->pend_purge_address) return BEAM_ALLOC_INVALID;
    for(BeamFunLease *lease=*leases;lease;lease=lease->next) {
        if(!beam_work_domain_charge(space->domain,1)) return BEAM_ALLOC_WORK_LIMIT;
        if(lease->owner==entry->owner) return BEAM_ALLOC_OK;
    }
    if(entry->owner->users==SIZE_MAX) return BEAM_ALLOC_NO_MEMORY;
    void *memory;
    if(beam_alloc_domain_allocate(space->domain,sizeof(BeamFunLease),&memory)!=BEAM_ALLOC_OK) return BEAM_ALLOC_NO_MEMORY;
    BeamFunLease *lease=memory; *lease=(BeamFunLease){*leases,entry,entry->owner,0};
    ++entry->owner->users; *leases=lease; return BEAM_ALLOC_OK;
}
BeamAllocStatus beam_fun_retain(BeamProcess *p,const BeamFunEntry *entry)
{
    if(!p || !p->entry_module) return BEAM_ALLOC_INVALID;
    return retain(p->entry_module->space,&p->fun_leases,entry);
}
BeamAllocStatus beam_fun_retain_export(BeamCodeSpace *space,BeamFunLease **leases,const Export *export,Uint *cost)
{
    if(!space || !leases || !export || !cost || !export->dispatch.addresses[0]) return BEAM_ALLOC_INVALID;
    BeamCodeModule *owner=export->owner;
    if(!owner) return BEAM_ALLOC_OK; /* Code-space native/instruction export; no module lease. */
    if(owner->space!=space || !owner->published) return BEAM_ALLOC_INVALID;
    for(BeamFunLease *lease=*leases;lease;lease=lease->next) {
        if(!beam_work_domain_charge(space->domain,1)) return BEAM_ALLOC_WORK_LIMIT;
        ++*cost;
        if(lease->owner==owner) return BEAM_ALLOC_OK;
    }
    if(owner->users==SIZE_MAX) return BEAM_ALLOC_NO_MEMORY;
    void *memory;
    if(beam_alloc_domain_allocate(space->domain,sizeof(BeamFunLease),&memory)!=BEAM_ALLOC_OK) return BEAM_ALLOC_NO_MEMORY;
    BeamFunLease *lease=memory; *lease=(BeamFunLease){*leases,NULL,owner,0};
    ++owner->users; *leases=lease; return BEAM_ALLOC_OK;
}
/* Prepare code ownership before copying a valid owned term into this process.
 * Term storage is not mutated; a failed preparation remains wholly owned by
 * the unpublished destination and is reclaimed by its destructor. */
static BeamAllocStatus retain_roots(BeamCodeSpace *space,BeamFunLease **leases,Eterm term,Uint *cost,int pin)
{
    Eterm local[64],*todo=local; size_t count=1,capacity=64;
    BeamAllocDomain *domain=space->domain;
    BeamAllocStatus status=BEAM_ALLOC_OK; todo[0]=term;
    while(count) {
        if(!beam_work_domain_charge(domain,1)) { status=BEAM_ALLOC_WORK_LIMIT; break; }
        Eterm value=todo[--count]; const Eterm *children=NULL; size_t n=0;
        ++*cost;
        if(is_list(value)) { children=list_val(value); n=2; }
        else if(is_boxed(value)) {
            const Eterm *pointer=boxed_val(value);
            if(is_arity_value(*pointer)) { children=pointer+1; n=arityval(*pointer); }
            else if((*pointer&_HEADER_SUBTAG_MASK)==MAP_SUBTAG) {
                (void)beam_map_object_words(pointer);
                children=pointer+beam_map_object_child_offset(pointer);
                n=beam_map_object_child_count(pointer);
            } else if(pin && *pointer==BEAM_HEADER_SUB_BITS) {
                if(!beam_bitstring_pin(value)) { status=BEAM_ALLOC_INVALID; break; }
            } else if((*pointer&_TAG_HEADER_MASK)==FUN_SUBTAG) {
                const BeamFun *fun=beam_fun(value);
                if(beam_fun_is_external(fun)) status=beam_fun_retain_export(space,leases,(const Export *)fun->entry.exp,cost);
                else status=retain(space,leases,fun->entry.fun);
                if(status!=BEAM_ALLOC_OK) break;
                children=fun->env; n=beam_fun_free(fun);
            }
        }
        if(n>capacity-count) {
            size_t next=capacity; void *memory;
            while(next-count<n) {
                if(next>SIZE_MAX/2/sizeof(Eterm)) { status=BEAM_ALLOC_NO_MEMORY; break; }
                next*=2;
            }
            if(status!=BEAM_ALLOC_OK) break;
            status=beam_alloc_domain_allocate(domain,next*sizeof(Eterm),&memory);
            if(status!=BEAM_ALLOC_OK) break;
            Eterm *grown=memory; memcpy(grown,todo,count*sizeof(Eterm));
            if(todo!=local) beam_release(domain,todo);
            todo=grown; capacity=next;
        }
        if(n) {
            if(!beam_work_domain_charge(domain,beam_work_bulk_units(n))) { status=BEAM_ALLOC_WORK_LIMIT; break; }
            memcpy(todo+count,children,n*sizeof(Eterm));
        }
        count+=n;
    }
    if(todo!=local) beam_release(domain,todo); return status;
}
BeamAllocStatus beam_fun_retain_roots(BeamCodeSpace *space,BeamFunLease **leases,Eterm term,Uint *cost)
{ return retain_roots(space,leases,term,cost,0); }
BeamAllocStatus beam_fun_retain_message_roots(BeamCodeSpace *space,BeamFunLease **leases,Eterm term,Uint *cost)
{ return retain_roots(space,leases,term,cost,1); }
BeamAllocStatus beam_fun_retain_term(BeamProcess *p,Eterm term,Uint *cost)
{
    return beam_fun_retain_roots(p->entry_module->space,&p->fun_leases,term,cost);
}
static void release(BeamCodeSpace *space,BeamFunLease *lease)
{
    BeamCodeModule *owner=lease->owner;
    if(!owner || !owner->users) abort();
    --owner->users; beam_release(space->domain,lease);
}
void beam_fun_release_prefix(BeamCodeSpace *space,BeamFunLease **leases,BeamFunLease *stop)
{
    while(*leases!=stop) {
        BeamFunLease *lease=*leases;
        if(!lease) abort(); /* the saved prefix boundary belongs to this list */
        *leases=lease->next; release(space,lease);
    }
}
void beam_fun_release_roots(BeamCodeSpace *space,BeamFunLease **leases)
{
    beam_fun_release_prefix(space,leases,NULL);
}
void beam_fun_leases_clear(BeamProcess *p)
{
    beam_fun_release_roots(p->entry_module->space,&p->fun_leases);
}
void beam_fun_marks_clear(BeamProcess *p)
{
    for(BeamFunLease *lease=p->fun_leases;lease;lease=lease->next) lease->marked=0;
}
void beam_fun_mark(BeamProcess *p,const BeamFunEntry *entry)
{
    for(BeamFunLease *lease=p->fun_leases;lease;lease=lease->next)
        if(lease->owner==entry->owner) { lease->marked=1; return; }
    abort(); /* no code pointer may outlive its defining-module lease */
}
void beam_fun_mark_export(BeamProcess *p,const Export *export)
{
    if(!export) abort();
    if(!export->owner) return;
    for(BeamFunLease *lease=p->fun_leases;lease;lease=lease->next)
        if(lease->owner==export->owner) { lease->marked=1; return; }
    abort(); /* external code is protected by an explicit module lease */
}
static int contains_code(BeamCodeModule *module,Uint address)
{
    return !(address%sizeof(BeamInstr)) && address>=(Uint)module->words && address<(Uint)(module->words+module->word_count);
}
Uint beam_fun_mark_code(BeamProcess *p)
{
    if(!p->running && p->status!=BEAM_PROCESS_READY && p->status!=BEAM_PROCESS_YIELDED) return 0;
    Uint cost=0;
    for(BeamFunLease *lease=p->fun_leases;lease;lease=lease->next) {
        BeamCodeModule *module=lease->owner; ++cost;
        if(contains_code(module,(Uint)p->i)) { lease->marked=1; continue; }
        /* Continuations are untagged native code words among initialized Y
         * roots. Conservatively retain a module for any matching stack word;
         * a dead closure must not free code underneath a suspended call. */
        for(const Eterm *slot=p->stop;slot<p->hend;++slot) {
            ++cost;
            if(contains_code(module,*slot)) { lease->marked=1; break; }
        }
    }
    return cost/16+(cost%16!=0);
}
BeamAllocStatus beam_fun_prepare_instruction(BeamProcess *p,const BeamInstr *pc,Uint *cost)
{
    *cost=0;
    BeamCodeSpace *space=p->entry_module->space;
    if(!space->has_fun_literals || pc==p->pc_native ||
       pc==space->apply_export.dispatch.addresses[0] ||
       pc==space->apply_fun_export.dispatch.addresses[0]) return BEAM_ALLOC_OK;
    /* The dispatch loop validates and caches the current code range before
     * reaching this hook. Reuse that proof instead of rescanning every module
     * at every instruction (which can starve heavy BIFs in large closures). */
    BeamCodeModule *module=p->pc_module;
    /* Native dispatch entries are not module code and cannot own literal
     * fun references. Module PCs were already established by pc_valid_work. */
    if(!module || !contains_code(module,(Uint)pc)) return BEAM_ALLOC_OK;
    size_t index=(size_t)(pc-module->words);
    /* Uses are in pc order: find the first at this instruction, if any. */
    const BeamLiteralFunUse *uses=module->literal_fun_uses; size_t low=0,high=module->literal_fun_use_count;
    while(low<high) {
        if(!beam_work_domain_charge(module->space->domain,1)) return BEAM_ALLOC_WORK_LIMIT;
        ++*cost;
        size_t middle=low+(high-low)/2;
        if(uses[middle].pc<index) low=middle+1; else high=middle;
    }
    for(;low<module->literal_fun_use_count && uses[low].pc==index;++low) {
        BeamAllocStatus status=uses[low].entry ? beam_fun_retain(p,uses[low].entry) :
            beam_fun_retain_export(space,&p->fun_leases,uses[low].external,cost);
        if(status!=BEAM_ALLOC_OK) return status;
    }
    return BEAM_ALLOC_OK;
}
/* Native beam_common.c call_fun's local loaded-fun and badfun/badarity
 * paths. Unloaded/purging/export fun effects have no admission: all accepted
 * entries carry a defining-module lease and a verified loaded code address. */
const BeamInstr *beam_fun_call(BeamProcess *p,unsigned arity)
{
    p->last_native_cost=0;
    /* apply/2 can present up to MAX_REG-1 arguments; larger-than-export
     * arities still require the ordinary badarity payload, not a refusal. */
    if(arity>=MAX_REG) { p->status=BEAM_PROCESS_INVALID; return NULL; }
    Eterm value=p->reg[arity]; const BeamFun *fun=beam_fun(value);
    if(!fun) { p->current=NULL; p->freason=BEAM_EXC_BADFUN; p->fvalue=value; return NULL; }
    if(beam_fun_is_external(fun)) {
        const Export *export=fun->entry.exp;
        if(!export || !export->dispatch.addresses[0]) { p->status=BEAM_PROCESS_REFUSED; return NULL; }
        int retained=!export->owner;
        for(BeamFunLease *lease=p->fun_leases;!retained && lease;lease=lease->next) {
            if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return NULL; }
            ++p->last_native_cost;
            retained=lease->owner==export->owner;
        }
        if(!retained || (export->owner && (export->owner->space!=p->entry_module->space || !export->owner->published))) {
            p->status=BEAM_PROCESS_REFUSED; return NULL;
        }
        if(beam_fun_arity(fun)==arity && export->info.mfa.arity==arity) return export->dispatch.addresses[0];
    } else {
        const BeamFunEntry *entry=fun->entry.fun; int retained=0;
        for(BeamFunLease *lease=p->fun_leases;lease;lease=lease->next) {
            if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return NULL; }
            ++p->last_native_cost;
            if(lease->owner==entry->owner) { retained=1; break; }
        }
        if(!retained || entry->owner->space!=p->entry_module->space ||
           !entry->owner->published || entry->pend_purge_address || !entry->dispatch.addresses[0]) {
            p->status=BEAM_PROCESS_REFUSED; return NULL;
        }
        if(beam_fun_arity(fun)==arity) {
            unsigned count=(unsigned)beam_fun_free(fun);
            if(arity+count>MAX_ARG || entry->arity!=(int)arity) { p->status=BEAM_PROCESS_INVALID; return NULL; }
        int found=0;
        for(size_t i=0;i<beam_code_module_function_count(entry->owner);++i) {
            if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return NULL; }
            const BeamInstr *info=(const BeamInstr *)entry->owner->words[i]; ++p->last_native_cost;
            const BeamInstr *end=i+1<beam_code_module_function_count(entry->owner)?
                (const BeamInstr *)entry->owner->words[i+1]:entry->owner->words+entry->owner->word_count;
            const BeamCodeInfo *header=(const BeamCodeInfo *)info;
            if(entry->dispatch.addresses[0]>=info+sizeof(BeamCodeInfo)/sizeof(BeamInstr) &&
               entry->dispatch.addresses[0]<end) {
                /* Older FunT entries can omit the function atom. The verified
                 * entry address and enclosing function header still bind it. */
                found=header->op==op_i_func_info_IaaI &&
                      header->mfa.module==entry->module &&
                      (!entry->function || header->mfa.function==entry->function) &&
                      header->mfa.arity==arity+count;
                break;
            }
        }
        if(!found) { p->status=BEAM_PROCESS_INVALID; return NULL; }
        if(!beam_work_domain_charge(p->entry_module->space->domain,count+beam_work_bulk_units(count))) {
            p->status=BEAM_PROCESS_WORK_LIMIT; return NULL;
        }
            for(unsigned i=0;i<count;++i) p->reg[arity+i]=fun->env[i];
            return entry->dispatch.addresses[0];
        }
    }
    /* Build the native {Fun,Args} badarity payload in one fallible reservation.
     * Both the argument registers and fun register survive moving collection. */
    uint64_t work=arity+beam_work_bulk_units(2*(uint64_t)arity+3);
    if(!beam_work_domain_charge(p->entry_module->space->domain,work)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return NULL;
    }
    p->last_native_cost+=work;
    size_t before=p->collections,need;
    if(!beam_size_add(2*(size_t)arity+3,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return NULL; }
    if(!beam_heap_reserve(p,need,arity+1)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
        return NULL;
    }
    if(before!=p->collections) p->last_native_cost+=p->last_gc_cost;
    Eterm args=NIL; value=p->reg[arity];
    for(unsigned i=arity;i;--i) { args=CONS(p->htop,p->reg[i-1],args); p->htop+=2; }
    p->freason=BEAM_EXC_BADARITY; p->fvalue=TUPLE2(p->htop,value,args); p->htop+=3;
    return NULL;
}
void beam_fun_sweep(BeamProcess *p)
{
    BeamFunLease **link=&p->fun_leases;
    while(*link) {
        BeamFunLease *lease=*link;
        if(lease->marked) link=&lease->next;
        else { *link=lease->next; release(p->entry_module->space,lease); }
    }
}
