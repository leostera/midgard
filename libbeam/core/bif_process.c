/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "process_internal.h"
#include "reference.h"
#include "flatmap.h"
#include "world_internal.h"
#include "exit_signal.h"
#include "message.h"
#include <stdio.h>
typedef enum {
    UNIQUE_DEFAULT=0, UNIQUE_POSITIVE=1, UNIQUE_MONOTONIC=2,
    UNIQUE_POSITIVE_MONOTONIC=3
} UniqueOptions;
static Eterm next_unique(BeamProcess *p,UniqueOptions options);
static Eterm unique_integer(BeamProcess *p,Eterm modifiers)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    UniqueOptions options=UNIQUE_DEFAULT; p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) goto work_failure;
    p->last_native_cost=1;
    while(is_list(modifiers)) {
        if(!beam_work_domain_charge(domain,1)) goto work_failure;
        ++p->last_native_cost; Eterm option=CAR(list_val(modifiers));
        if(option==am_positive) options=(UniqueOptions)(options|UNIQUE_POSITIVE);
        else if(option==am_monotonic) options=(UniqueOptions)(options|UNIQUE_MONOTONIC);
        else goto badarg;
        modifiers=CDR(list_val(modifiers));
    }
    if(!is_nil(modifiers)) goto badarg;
    /* The sequence spans the Engine, so its query and publication hold the
     * Engine mutex: Isolates on other workers draw from the same stream. */
    BeamEngine *engine=p->entry_module->space->engine;
    BeamEngineLock lock=beam_engine_lock(engine);
    Eterm result=next_unique(p,options);
    beam_engine_unlock(engine,lock);
    return result;
work_failure:
    p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
static Eterm next_unique(BeamProcess *p,UniqueOptions options)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    BeamUniqueSequence *sequence=&p->entry_module->space->engine->unique_sequences[!!(options&UNIQUE_MONOTONIC)];
    if(sequence->exhausted) { p->freason=BEAM_EXC_SYSTEM_LIMIT; return THE_NON_VALUE; }
    Eterm result,words[4]; const Uint offset=(Uint)(-MIN_SMALL);
    if(!(options&UNIQUE_POSITIVE) && !sequence->high && sequence->low<offset) {
        result=make_small(MIN_SMALL+(Sint)sequence->low);
    } else {
        if(options&UNIQUE_POSITIVE) {
            words[1]=sequence->low+1;
            words[2]=sequence->high+(words[1]==0);
            words[3]=!words[1] && !words[2];
        } else {
            words[1]=sequence->low-offset;
            words[2]=sequence->high-(sequence->low<offset); words[3]=0;
        }
        if(!words[3] && !words[2] && words[1]<=(Uint)MAX_SMALL) result=make_small((Sint)words[1]);
        else {
            size_t digits=words[3]?3:words[2]?2:1,need,collections=p->collections;
            words[0]=_make_header(digits,POS_BIG_SUBTAG);
            if(!beam_work_domain_charge(domain,digits+1)) goto work_failure;
            p->last_native_cost+=digits+1;
            if(!beam_size_add(digits+1,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
            if(!beam_heap_reserve(p,need,MAX_REG)) {
                BeamAllocStatus cause=beam_alloc_domain_failure(domain);
                p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
                    cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
                return THE_NON_VALUE;
            }
            if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
            result=make_boxed(p->htop); memcpy(p->htop,words,(digits+1)*sizeof(Eterm)); p->htop+=digits+1;
        }
    }
    /* Serialized, infallible publication. Failed parsing, charging or GC cannot
     * consume a value. Gaps after a successful query are allowed, as for refs. */
    if(sequence->low==UINT64_MAX && sequence->high==UINT64_MAX) sequence->exhausted=1;
    else if(++sequence->low==0) ++sequence->high;
    return result;
work_failure:
    p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
}
Eterm beam_bif_unique_integer_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{ (void)args; (void)instruction; return unique_integer(p,NIL); }
Eterm beam_bif_unique_integer_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{ (void)instruction; return unique_integer(p,args[0]); }

/* Identity is allocated on first observation, with no moving-heap allocation.
 * The directory is owned by the world/code namespace and keeps its generations
 * after the last process exits. Spawn must obtain identity before publication;
 * no spawn, signal or mailbox capability follows from self/0 alone. */
BeamProcessStatus beam_process_identity(BeamProcess *p,Eterm *out)
{
    if(!p || !out || (p->status!=BEAM_PROCESS_READY && p->status!=BEAM_PROCESS_YIELDED)) return BEAM_PROCESS_INVALID;
    p->last_native_cost=1;
    if(p->identity.owner) { *out=p->identity.id; return BEAM_PROCESS_READY; }
    BeamCodeSpace *space=p->entry_module->space;
    BeamPidTable *table=space->pids;
    if(!table) {
        BeamPidStatus status=beam_pid_table_create(space,1024,&table);
        if(status!=BEAM_PID_OK) return status==BEAM_PID_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_INVALID;
        p->last_native_cost+=1024/16;
    }
    BeamPidStatus status=beam_pid_insert(table,&p->identity,p);
    if(status!=BEAM_PID_OK) {
        if(!space->pids && beam_pid_table_destroy(table)!=BEAM_PID_OK) abort();
        return status==BEAM_PID_FULL?BEAM_PROCESS_LIMIT:status==BEAM_PID_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_INVALID;
    }
    space->pids=table; *out=p->identity.id; return BEAM_PROCESS_READY;
}
/* A host-created root leads its own group; no host I/O PID is fabricated.
 * Guest children receive the parent's PID-valued setting before publication. */
BeamProcessStatus beam_process_group_leader(BeamProcess *p,Eterm *out)
{
    if(!p || !out) return BEAM_PROCESS_INVALID;
    if(is_nil(p->group_leader)) {
        Eterm pid; BeamProcessStatus status=beam_process_identity(p,&pid);
        if(status!=BEAM_PROCESS_READY) return status;
        p->group_leader=pid;
    }
    assert(is_internal_pid(p->group_leader));
    *out=p->group_leader; return BEAM_PROCESS_READY;
}
Eterm beam_bif_group_leader_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    Eterm leader; BeamProcessStatus status=beam_process_group_leader(p,&leader);
    if(status==BEAM_PROCESS_READY) return leader;
    p->status=status; return THE_NON_VALUE;
}
Eterm beam_bif_group_leader_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=2;
    BeamCodeSpace *space=p->entry_module->space;
    if(!beam_work_domain_charge(space->domain,2)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_pid(args[0]) || !is_pid(args[1])) goto badarg;
    if(!is_internal_pid(args[0]) || !is_internal_pid(args[1])) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    BeamProcess *target=beam_pid_lookup(space->pids,args[1]);
    if(!target) goto badarg;
    /* The leader itself may already be dead; setting its PID does not retain
     * that process. Only the target must exist at this serialized boundary. */
    target->group_leader=args[0];
    beam_work_cross_effect(p->work_active,target->work_birth); return am_true;
 badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
/* bif.c:send_2 delegates to the same local delivery path as the send
 * instruction. Charge invocation before lookup, allocation or publication. */
Eterm beam_bif_port_info_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_port(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    /* This code space owns no host ports; a well-formed port term therefore
     * names a closed port, whose native info query is undefined. */
    return am_undefined;
}
Eterm beam_bif_port_info_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_port(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    return am_undefined;
}
Eterm beam_bif_yield_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->yield_requested=1; return am_true;
}
Eterm beam_bif_send_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    Eterm result=beam_erl_send(p,args[0],args[1]);
    ++p->last_native_cost; return result;
}
Eterm beam_bif_send_3(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost; int no_suspend=0,no_connect=0; Eterm options=args[2];
    while(is_list(options)) {
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost; Eterm option=CAR(list_val(options));
        if(option==am_nosuspend) no_suspend=1;
        else if(option==am_noconnect) no_connect=1;
        else { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        options=CDR(list_val(options));
    }
    if(!is_nil(options)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    Uint validation_cost=p->last_native_cost; Eterm destination=args[0];
    if(is_external_pid(destination)) {
        if(no_connect) return am_noconnect;
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","send",3,
            "erlang:send/3 denied: DISTRIBUTION"};
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    if(is_port(destination)) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_HOST_PORT,"erlang","send",3,
            "erlang:send/3 denied: HOST_PORT"};
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    Eterm result=beam_erl_send(p,destination,args[1]);
    p->last_native_cost+=validation_cost;
    if(is_non_value(result)) return result;
    (void)no_suspend; return am_ok;
}
/* Collection is transactional: failure precedes every forwarding write.
 * Domain borrowing keeps all work charged to the requesting invocation. */
static Eterm collect_process(BeamProcess *caller,BeamProcess *target,size_t live)
{
    if(!beam_process_collect_live(target,0,live)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(caller->entry_module->space->domain);
        caller->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    caller->last_native_cost+=target->last_gc_cost;
    if(caller!=target) beam_work_cross_effect(caller->work_active,target->work_birth);
    return am_true;
}
Eterm beam_bif_garbage_collect_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    return collect_process(p,p,0);
}
Eterm beam_bif_garbage_collect_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    BeamCodeSpace *space=p->entry_module->space;
    if(!beam_work_domain_charge(space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_internal_pid(args[0])) {
        if(is_pid(args[0])) p->status=BEAM_PROCESS_REFUSED;
        else p->freason=BEAM_EXC_BADARG;
        return THE_NON_VALUE;
    }
    BeamProcess *target=beam_pid_lookup(space->pids,args[0]);
    if(!target) return am_false;
    /* The shared worker and Engine serialization leave every other process at
     * a saved dispatch boundary. Preserve its whole initialized X bank: the
     * requester's arity says nothing about the target continuation's liveness. */
    assert(target==p || !target->running);
    return collect_process(p,target,target==p?1:MAX_REG);
}
static Eterm ascii_list(BeamProcess *p,const char *text,size_t length)
{
    size_t words,need,collections=p->collections;
    if(!beam_size_mul(length,2,&words) || !beam_size_add(words,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(p->entry_module->space->domain,(Uint)length)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=(Uint)length;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm list=NIL;
    for(size_t i=length;i>0;--i) {
        p->htop[0]=make_small((unsigned char)text[i-1]); p->htop[1]=list;
        list=make_list(p->htop); p->htop+=2;
    }
    return list;
}
static int ascii_string(BeamProcess *p,Eterm value,char *text,size_t capacity,size_t *length)
{
    size_t n=0; Eterm tail=value;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
        ++p->last_native_cost;
        Eterm head=CAR(list_val(tail));
        if(!is_small(head) || signed_val(head)<0 || signed_val(head)>127 || n==capacity) {
            p->freason=BEAM_EXC_BADARG; return 0;
        }
        text[n++]=(char)signed_val(head); tail=CDR(list_val(tail));
    }
    if(!is_nil(tail)) { p->freason=BEAM_EXC_BADARG; return 0; }
    *length=n; return 1;
}
static int decimal_component(const char *text,size_t length,size_t *offset,char separator,Uint maximum,Uint *value)
{
    size_t i=*offset; Uint n=0; size_t digits=0;
    while(i<length && text[i]>='0' && text[i]<='9') {
        unsigned digit=(unsigned)(text[i]-'0');
        if(n>(maximum-digit)/10) return 0;
        n=n*10+digit; ++i; ++digits;
    }
    if(!digits || i>=length || text[i]!=separator) return 0;
    *offset=i+1; *value=n; return 1;
}
Eterm beam_bif_pid_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_pid(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(!is_internal_pid(args[0])) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    Uint number,serial;
    if(!beam_pid_components(p->entry_module->space->pids,args[0],&number,&serial)) {
        p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
    }
    char text[64]; int length=snprintf(text,sizeof(text),"<0.%u.%u>",(unsigned)number,(unsigned)serial);
    if(length<=0 || (size_t)length>=sizeof(text)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    return ascii_list(p,text,(size_t)length);
}
Eterm beam_bif_list_to_pid_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=0;
    char text[64]; size_t length=0,offset=0; Uint number,serial; Eterm result;
    if(!ascii_string(p,args[0],text,sizeof(text),&length)) return THE_NON_VALUE;
    if(length<7 || text[0]!='<' || text[1]!='0' || text[2]!='.') goto badarg;
    offset=3;
    if(!decimal_component(text,length,&offset,'.',(UINT64_C(1)<<28)-1,&number) ||
       !decimal_component(text,length,&offset,'>',UINT32_MAX,&serial) || offset!=length) goto badarg;
    if(!beam_pid_from_components(p->entry_module->space->pids,number,serial,&result)) {
        p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
    }
    return result;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_ref_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    const BeamOrdinaryRef *ref=beam_reference(args[0]);
    if(!ref) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    char text[64]; int length=snprintf(text,sizeof(text),"#Ref<%u.%u.%u>",ref->num[2],ref->num[1],ref->num[0]);
    if(length<=0 || (size_t)length>=sizeof(text)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    return ascii_list(p,text,(size_t)length);
}
Eterm beam_bif_list_to_ref_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=0;
    char text[64]; size_t length=0,offset=0; Uint first,second,third;
    if(!ascii_string(p,args[0],text,sizeof(text),&length)) return THE_NON_VALUE;
    if(length<10 || memcmp(text,"#Ref<",5)) goto badarg;
    offset=5;
    if(!decimal_component(text,length,&offset,'.',UINT32_MAX,&first) ||
       !decimal_component(text,length,&offset,'.',UINT32_MAX,&second) ||
       !decimal_component(text,length,&offset,'>',UINT32_MAX,&third) || offset!=length) goto badarg;
    size_t need;
    if(!beam_size_add(BEAM_REF_WORDS,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(p->entry_module->space->domain,BEAM_REF_WORDS)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=BEAM_REF_WORDS;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    Eterm result=beam_reference_from_numbers(p->htop,(uint32_t)first,(uint32_t)second,(uint32_t)third);
    p->htop+=BEAM_REF_WORDS; return result;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_port_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_port(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(!is_internal_port(args[0])) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    char text[64]; unsigned long long number=(unsigned long long)(args[0]>>_TAG_IMMED1_SIZE);
    int length=snprintf(text,sizeof(text),"#Port<0.%llu>",number);
    if(length<=0 || (size_t)length>=sizeof(text)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    return ascii_list(p,text,(size_t)length);
}
Eterm beam_bif_list_to_port_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=0;
    char text[64]; size_t length=0,offset=0; Uint channel,number;
    if(!ascii_string(p,args[0],text,sizeof(text),&length)) return THE_NON_VALUE;
    if(length<10 || memcmp(text,"#Port<",6)) goto badarg;
    offset=6;
    if(!decimal_component(text,length,&offset,'.',UINT32_MAX,&channel) ||
       !decimal_component(text,length,&offset,'>',UINT64_MAX>>_TAG_IMMED1_SIZE,&number) || offset!=length) goto badarg;
    if(channel) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    return (number<<_TAG_IMMED1_SIZE)|_TAG_IMMED1_PORT;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_self_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction;
    Eterm result;
    BeamProcessStatus status=beam_process_identity(p,&result);
    if(status==BEAM_PROCESS_READY) return result;
    p->status=status; return THE_NON_VALUE;
}
/* Ordinary local process monitor: validate before effects, stage the ref and
 * either a pair of monitor halves or an owned immediate noproc notification.
 * The reference counter and heap top commit only after fallible work ends. */
static Eterm monitor_process(BeamProcess *p,Eterm type,Eterm target,Eterm tag)
{
    BeamCodeSpace *space=p->entry_module->space;
    BeamAllocDomain *domain=space->domain; Eterm name=NIL;
    p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) goto work;
    if(type!=am_process) {
        if(type==am_port) {
            if(is_atom(target) || (target&_TAG_IMMED1_MASK)==_TAG_IMMED1_PORT ||
               (is_boxed(target) && (*boxed_val(target)&_TAG_HEADER_MASK)==EXTERNAL_PORT_SUBTAG)) goto refused;
            if(is_tuple(target)) {
                Eterm *tuple=tuple_val(target);
                if(arityval(tuple[0])==2 && is_atom(tuple[1]) && is_atom(tuple[2]) && tuple[2]==space->node_name) goto refused;
            }
        }
        if(type==am_time_offset && target==am_clock_service) goto refused;
        goto badarg;
    }
    if(is_tuple(target)) {
        Eterm *tuple=tuple_val(target);
        if(arityval(tuple[0])!=2 || !is_atom(tuple[1]) || !is_atom(tuple[2])) goto badarg;
        if(tuple[2]!=space->node_name) goto refused;
        target=tuple[1];
    }
    if(is_atom(target)) name=target;
    else if(!is_internal_pid(target)) { if(is_pid(target)) goto refused; goto badarg; }
    if(!p->world || !p->running) goto refused;
    BeamProcess *other=is_atom(name)?beam_registry_lookup(space,name,&p->last_native_cost):beam_pid_lookup(space->pids,target);
    if(beam_alloc_domain_failure(domain)==BEAM_ALLOC_WORK_LIMIT) goto work;
    if(p->entry_module->space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t need,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(domain,BEAM_REF_WORDS)) goto work;
    p->last_native_cost+=BEAM_REF_WORDS;
    if(!beam_heap_reserve(p,need,2)) goto memory;
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter);
    if(other && other!=p) {
        if(!beam_work_domain_charge(domain,2)) goto work;
        Uint prior=p->last_native_cost; Eterm pid;
        BeamProcessStatus status=beam_process_identity(p,&pid); p->last_native_cost+=prior+2;
        if(status!=BEAM_PROCESS_READY) { if(status==BEAM_PROCESS_NO_MEMORY) goto memory; p->status=status; return THE_NON_VALUE; }
        BeamMonitor *monitor;
        if(beam_monitor_prepare(p,ref,&monitor)!=BEAM_PROCESS_READY) goto memory;
        monitor->target_name=name; monitor->down_tag=tag;
        beam_monitor_publish(monitor,other);
    } else if(!other) {
        Eterm named[3]={make_arityval(2),name,space->node_name};
        Eterm object=is_atom(name)?make_boxed(named):target;
        Eterm tuple[6]={make_arityval(5),tag,ref,am_process,object,am_noproc};
        BeamMessage *message; Uint cost=0;
        BeamProcessStatus status=beam_message_create(space,make_boxed(tuple),&message,&cost); p->last_native_cost+=cost;
        if(status!=BEAM_PROCESS_READY) { if(status==BEAM_PROCESS_NO_MEMORY) goto memory; p->status=status; return THE_NON_VALUE; }
        if(!beam_work_domain_charge(domain,1)) { beam_message_destroy(message); goto work; }
        ++p->last_native_cost;
        status=beam_message_deliver(p,message);
        if(status!=BEAM_PROCESS_READY) { beam_message_destroy(message); p->status=status; return THE_NON_VALUE; }
    }
    p->htop+=BEAM_REF_WORDS; ++p->entry_module->space->reference_counter; return ref;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
refused: p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
work: p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
memory: {
    BeamAllocStatus cause=beam_alloc_domain_failure(domain);
    p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
        (cause==BEAM_ALLOC_LIMIT || cause==BEAM_ALLOC_OK)?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
    return THE_NON_VALUE;
}
}
Eterm beam_bif_monitor_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    return monitor_process(p,args[0],args[1],am_DOWN);
}
Eterm beam_bif_monitor_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    Eterm options=args[2],tag=am_DOWN; size_t count=0;
    while(is_list(options)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++count>64) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
        Eterm option=CAR(list_val(options)); options=CDR(list_val(options));
        if(!is_tuple(option)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        Eterm *tuple=tuple_val(option);
        if(arityval(tuple[0])!=2 || tuple[1]!=am_tag || !is_atom(tuple[2])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        tag=tuple[2];
    }
    if(!is_nil(options)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    return monitor_process(p,args[0],args[1],tag);
}
Eterm beam_bif_demonitor_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!beam_reference(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    beam_monitor_demonitor(p,args[0],0);
    return p->status==BEAM_PROCESS_WORK_LIMIT?THE_NON_VALUE:am_true;
}
Eterm beam_bif_spawn_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    if(!is_atom(args[0])) goto badarg;
    const BeamFun *fun=beam_fun(args[1]); BeamSpawnMfa mfa={0}; int is_fun=0;
    if(fun) {
        if(beam_fun_arity(fun)!=0) goto badarg;
        is_fun=1;
    } else if(is_tuple(args[1])) {
        Eterm *tuple=tuple_val(args[1]);
        if(arityval(tuple[0])!=2 || !is_atom(tuple[1]) || !is_atom(tuple[2])) goto badarg;
        mfa=(BeamSpawnMfa){tuple[1],tuple[2],NIL,0};
    } else goto badarg;
    if(args[0]!=p->entry_module->space->node_name) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn",2,
            "erlang:spawn/2 denied: DISTRIBUTION"};
        uint64_t validation_cost=p->last_native_cost;
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    if(!p->world || !p->running) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    Eterm pid; BeamProcessStatus status=is_fun?beam_task_spawn_fun_locked(p->world,p,args[1],&pid):
        beam_task_spawn_mfa_locked(p->world,p,&mfa,&pid);
    if(status==BEAM_PROCESS_READY) return pid;
    p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}

/* Native spawn_3/erl_create_process boundary: atoms and a proper argument
 * list are required. This executable slice owns the erlang:apply(F,[]) startup
 * for local fun/0 only; other valid MFAs/apply shapes refuse infrastructure
 * admission rather than pretending to be badarg or silently changing spawn/1
 * (which remains an Erlang wrapper, not a native BIF identity). */
static int spawn_mfa_input(BeamProcess *,Eterm *,BeamSpawnMfa *);
Eterm beam_bif_hibernate_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    size_t collections=p->collections;
    if(!beam_process_collect_live(p,0,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    /* hibernate/0 retains the live continuation. A queued message means no
     * sleep is needed; otherwise delivery wakes this process at the next BEAM
     * instruction without substituting a restart MFA or clearing its stack. */
    p->hibernating=0; p->waiting=p->messages.first==NULL;
    p->flags&=~(F_INSLPQUEUE|F_TIMO); p->yield_requested=1;
    return am_ok;
}
Eterm beam_bif_hibernate_3(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    if(!is_atom(args[0]) || !is_atom(args[1])) goto badarg;
    Eterm restart_args[MAX_ARG],tail=args[2]; size_t arity=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,2)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        p->last_native_cost+=2;
        if(arity==MAX_ARG) { p->freason=BEAM_EXC_SYSTEM_LIMIT; return THE_NON_VALUE; }
        Eterm *cell=list_val(tail); restart_args[arity++]=cell[0]; tail=cell[1];
    }
    if(!is_nil(tail)) goto badarg;
    Export *entry=beam_export_find(p->entry_module->space,args[0],args[1],(unsigned)arity);
    if(!entry || !entry->owner || !entry->dispatch.addresses[0]) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }

    Eterm saved_regs[MAX_REG]; memcpy(saved_regs,p->reg,sizeof(saved_regs));
    const BeamInstr *saved_pc=p->i; const BeamMFA *saved_current=p->current;
    Eterm *saved_stack=p->stop; Eterm saved_return=*saved_stack;
    Uint saved_arity=p->arity; size_t saved_reservation=p->heap_reserved;
    for(size_t i=0;i<MAX_REG;++i) p->reg[i]=i<arity?restart_args[i]:NIL;
    p->i=entry->dispatch.addresses[0]; p->current=&entry->info.mfa;
    p->arity=(Uint)arity; p->heap_reserved=0; p->stop=p->hend-1;
    *p->stop=(Eterm)beam_host_return;
    size_t collections=p->collections;
    if(!beam_process_collect_live(p,0,MAX_REG)) {
        memcpy(p->reg,saved_regs,sizeof(saved_regs)); p->i=saved_pc; p->current=saved_current;
        p->arity=saved_arity; p->heap_reserved=saved_reservation; p->stop=saved_stack; *saved_stack=saved_return;
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    p->hibernating=p->messages.first==NULL; p->waiting=p->hibernating;
    p->flags&=~(F_INSLPQUEUE|F_TIMO);
    p->status=BEAM_PROCESS_YIELDED; return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_monitor_4(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction;
    if(!is_atom(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    BeamSpawnMfa start; if(!spawn_mfa_input(p,args+1,&start)) return THE_NON_VALUE;
    if(args[0]!=p->entry_module->space->node_name) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_monitor",4,
            "erlang:spawn_monitor/4 denied: DISTRIBUTION"};
        uint64_t validation_cost=p->last_native_cost;
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    if(p->entry_module->space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t need,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS+3,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm parent_pid; BeamProcessStatus status=beam_process_identity(p,&parent_pid);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter); p->htop+=BEAM_REF_WORDS;
    Eterm *uncommitted_heap=p->htop-BEAM_REF_WORDS;
    BeamMonitor *monitor; status=beam_monitor_prepare(p,ref,&monitor);
    if(status!=BEAM_PROCESS_READY) { p->htop=uncommitted_heap; p->status=status; return THE_NON_VALUE; }
    start.arguments=args[3]; Eterm pid;
    status=beam_task_spawn_mfa_monitored_locked(p->world,p,&start,monitor,&pid);
    if(status!=BEAM_PROCESS_READY) {
        beam_monitor_discard(monitor); p->htop=uncommitted_heap;
        p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
    }
    ++p->entry_module->space->reference_counter;
    Eterm result=TUPLE2(p->htop,pid,ref); p->htop+=3; return result;
}
Eterm beam_bif_spawn_monitor_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    if(!is_atom(args[0])) goto badarg;
    const BeamFun *fun=beam_fun(args[1]); BeamSpawnMfa mfa={0}; int is_fun=0;
    if(fun) { if(beam_fun_arity(fun)!=0) goto badarg; is_fun=1; }
    else if(is_tuple(args[1])) {
        Eterm *tuple=tuple_val(args[1]);
        if(arityval(tuple[0])!=2 || !is_atom(tuple[1]) || !is_atom(tuple[2])) goto badarg;
        mfa=(BeamSpawnMfa){tuple[1],tuple[2],NIL,0};
    } else goto badarg;
    if(args[0]!=p->entry_module->space->node_name) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_monitor",2,
            "erlang:spawn_monitor/2 denied: DISTRIBUTION"};
        uint64_t validation_cost=p->last_native_cost;
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    if(!p->world || !p->running) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    if(p->entry_module->space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t need,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS+3,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm parent_pid; BeamProcessStatus status=beam_process_identity(p,&parent_pid);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter); p->htop+=BEAM_REF_WORDS;
    Eterm *uncommitted_heap=p->htop-BEAM_REF_WORDS;
    BeamMonitor *monitor; status=beam_monitor_prepare(p,ref,&monitor);
    if(status!=BEAM_PROCESS_READY) { p->htop=uncommitted_heap; p->status=status; return THE_NON_VALUE; }
    Eterm pid; status=is_fun?beam_task_spawn_fun_monitored_locked(p->world,p,args[1],monitor,&pid):
        beam_task_spawn_mfa_monitored_locked(p->world,p,&mfa,monitor,&pid);
    if(status!=BEAM_PROCESS_READY) {
        beam_monitor_discard(monitor); p->htop=uncommitted_heap;
        p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
    }
    ++p->entry_module->space->reference_counter;
    Eterm result=TUPLE2(p->htop,pid,ref); p->htop+=3; return result;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_link_4(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction;
    if(!is_atom(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    BeamSpawnMfa start; if(!spawn_mfa_input(p,args+1,&start)) return THE_NON_VALUE;
    if(args[0]!=p->entry_module->space->node_name) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_link",4,
            "erlang:spawn_link/4 denied: DISTRIBUTION"};
        uint64_t validation_cost=p->last_native_cost;
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    BeamLink *link; BeamProcessStatus status=beam_link_prepare(p,&link);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm pid; status=beam_task_spawn_mfa_linked_locked(p->world,p,&start,link,&pid);
    if(status==BEAM_PROCESS_READY) return pid;
    beam_link_discard(link); p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status;
    return THE_NON_VALUE;
}
Eterm beam_bif_spawn_link_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    if(!is_atom(args[0])) goto badarg;
    const BeamFun *fun=beam_fun(args[1]); BeamSpawnMfa mfa={0}; int is_fun=0;
    if(fun) { if(beam_fun_arity(fun)!=0) goto badarg; is_fun=1; }
    else if(is_tuple(args[1])) {
        Eterm *tuple=tuple_val(args[1]);
        if(arityval(tuple[0])!=2 || !is_atom(tuple[1]) || !is_atom(tuple[2])) goto badarg;
        mfa=(BeamSpawnMfa){tuple[1],tuple[2],NIL,0};
    } else goto badarg;
    if(args[0]!=p->entry_module->space->node_name) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_link",2,
            "erlang:spawn_link/2 denied: DISTRIBUTION"};
        uint64_t validation_cost=p->last_native_cost;
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    if(!p->world || !p->running) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    BeamLink *link; BeamProcessStatus status=beam_link_prepare(p,&link);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm pid; status=is_fun?beam_task_spawn_fun_linked_locked(p->world,p,args[1],link,&pid):
        beam_task_spawn_mfa_linked_locked(p->world,p,&mfa,link,&pid);
    if(status==BEAM_PROCESS_READY) return pid;
    beam_link_discard(link); p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status;
    return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_4(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction;
    if(!is_atom(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    BeamSpawnMfa start;
    if(!spawn_mfa_input(p,args+1,&start)) return THE_NON_VALUE;
    if(args[0]!=p->entry_module->space->node_name) {
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn",4,
            "erlang:spawn/4 denied: DISTRIBUTION"};
        uint64_t validation_cost=p->last_native_cost;
        Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
        p->last_native_cost+=validation_cost; return THE_NON_VALUE;
    }
    Eterm pid; BeamProcessStatus status=beam_task_spawn_mfa_locked(p->world,p,&start,&pid);
    if(status==BEAM_PROCESS_READY) return pid;
    p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_3(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction;
    p->last_native_cost=1;
    if(!is_atom(args[0]) || !is_atom(args[1])) goto badarg;
    Eterm tail=args[2]; size_t length=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++length>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost; tail=list_val(tail)[1];
    }
    if(!is_nil(tail)) goto badarg;
    if(args[0]!=am_erlang || args[1]!=am_apply || length!=2) goto refused;
    Eterm *first=list_val(args[2]),*second=list_val(first[1]);
    const BeamFun *fun=beam_fun(first[0]);
    if(!is_nil(second[0]) || !fun || beam_fun_arity(fun)!=0 || !p->world || !p->running) goto refused;
    Eterm pid; Uint validation_cost=p->last_native_cost;
    p->last_native_cost=1; /* task preparation plus any child-copy work */
    BeamProcessStatus status=beam_task_spawn_fun_locked(p->world,p,first[0],&pid);
    p->last_native_cost+=validation_cost;
    if(status==BEAM_PROCESS_READY) return pid;
    p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
refused:
    p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
}
static int spawn_mfa_input(BeamProcess *p,Eterm *args,BeamSpawnMfa *out)
{
    p->last_native_cost=1; BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) goto work;
    if(!is_atom(args[0]) || !is_atom(args[1])) goto badarg;
    Eterm tail=args[2]; size_t arity=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,1)) goto work;
        ++p->last_native_cost; ++arity; tail=CDR(list_val(tail));
    }
    if(!is_nil(tail)) goto badarg;
    if(arity>MAX_ARG) { p->freason=BEAM_EXC_SYSTEM_LIMIT; return 0; }
    if(!p->world || !p->running) { p->status=BEAM_PROCESS_REFUSED; return 0; }
    *out=(BeamSpawnMfa){args[0],args[1],args[2],(unsigned)arity}; return 1;
badarg: p->freason=BEAM_EXC_BADARG; return 0;
work: p->status=BEAM_PROCESS_WORK_LIMIT; return 0;
}
Eterm beam_bif_dt_spread_tag_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(args[0]!=am_true && args[0]!=am_false) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    /* OTP's non-VM-probe build has no dynamic trace tag and returns true. */
    return am_true;
}
Eterm beam_bif_dt_restore_tag_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(args[0]!=am_true) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    return am_true;
}
Eterm beam_bif_match_spec_test_3(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain; p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(args[2]!=am_table && args[2]!=am_trace) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    Eterm clauses=args[1];
    for(unsigned i=0;i<5;++i) {
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost;
    }
    if(!is_list(clauses) || !is_nil(CDR(list_val(clauses)))) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    Eterm clause=CAR(list_val(clauses));
    if(!is_tuple(clause) || arityval(*tuple_val(clause))!=3 ||
       tuple_val(clause)[1]!=am_Underscore || !is_nil(tuple_val(clause)[2]) ||
       !is_list(tuple_val(clause)[3]) || CAR(list_val(tuple_val(clause)[3]))!=am_DollarUnderscore ||
       !is_nil(CDR(list_val(tuple_val(clause)[3])))) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    size_t need,collections=p->collections;
    if(!beam_size_add(5,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_work_domain_charge(domain,5)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=5;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm value=args[0]; Eterm *tuple=p->htop; tuple[0]=make_arityval(4);
    tuple[1]=am_ok; tuple[2]=value; tuple[3]=NIL; tuple[4]=NIL;
    Eterm result=make_tuple(tuple); p->htop+=5; return result;
}
Eterm beam_bif_port_get_data_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    /* This runtime owns no host ports or per-port data slots. Consequently no
     * term can name a live local port, matching the BIF's badarg on a stale or
     * foreign port rather than inventing an undefined value. */
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_request_abandon_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    if(!beam_reference(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    /* Local requests are fully committed, including their reply message, before
     * spawn_request/5 returns. A later abandonment therefore finds no pending
     * operation and leaves the ordered success reply intact. */
    return am_false;
}
Eterm beam_bif_spawn_request_5(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamCodeSpace *space=p->entry_module->space; BeamAllocDomain *domain=space->domain;
    static const BeamCapabilityFailure remote_spawn={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_request",5,
        "erlang:spawn_request/5 remote nodes denied: DISTRIBUTION"};
    BeamSpawnMfa start; p->last_native_cost=0;
    if(!is_atom(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(args[0]!=space->node_name) return beam_process_deny_capability(p,&remote_spawn);
    if(!spawn_mfa_input(p,args+1,&start)) return THE_NON_VALUE;
    if(!is_nil(args[4])) {
        if(!is_list(args[4])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        Eterm options=args[4];
        while(is_list(options)) {
            if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
            ++p->last_native_cost; options=CDR(list_val(options));
        }
        if(!is_nil(options)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
        p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
    }
    if(p->messages.mq_len==INTPTR_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    Uint input_cost=p->last_native_cost; Eterm sender;
    BeamProcessStatus status=beam_process_identity(p,&sender);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Uint identity_cost=p->last_native_cost; p->last_native_cost=input_cost+identity_cost;
    if(!beam_work_domain_charge(domain,9+1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=10;
    size_t need,collections=p->collections;
    if(!beam_size_add(8,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:BEAM_PROCESS_NO_MEMORY;
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Uint prepared_cost=p->last_native_cost;
    if(!spawn_mfa_input(p,args+1,&start)) { p->last_native_cost+=prepared_cost; return THE_NON_VALUE; }
    p->last_native_cost+=prepared_cost;
    Eterm *rollback_top=p->htop,*tuple;
    Eterm reference=beam_reference_write(p->htop,space->reference_counter); p->htop+=BEAM_REF_WORDS;
    tuple=p->htop; tuple[0]=make_arityval(4); tuple[1]=am_spawn_reply;
    tuple[2]=reference; tuple[3]=am_ok; tuple[4]=NIL;
    Eterm reply=make_boxed(tuple); p->htop+=5;
    BeamMessage *message=NULL; Uint message_cost=0;
    status=beam_message_create(space,reply,&message,&message_cost);
    if(status!=BEAM_PROCESS_READY) {
        p->htop=rollback_top; p->status=status; return THE_NON_VALUE;
    }
    message->m[2]=sender;
    Eterm child;
    status=beam_task_spawn_mfa_locked(p->world,p,&start,&child);
    if(status!=BEAM_PROCESS_READY) {
        beam_message_destroy(message); p->htop=rollback_top;
        p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
    }
    tuple_val(message->m[0])[4]=child;
    if(beam_message_deliver(p,message)!=BEAM_PROCESS_READY) abort();
    ++space->reference_counter;
    p->last_native_cost+=message_cost;
    return reference;
}
Eterm beam_bif_spawn_link_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; BeamSpawnMfa start;
    if(!spawn_mfa_input(p,args,&start)) return THE_NON_VALUE;
    Eterm from; BeamProcessStatus status=beam_process_identity(p,&from);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    BeamLink *link; status=beam_link_prepare(p,&link);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm pid;
    if(start.module==am_erlang && start.function==am_apply && start.arity==2) {
        Eterm fun=CAR(list_val(start.arguments)),arguments=CAR(list_val(CDR(list_val(start.arguments))));
        const BeamFun *value=beam_fun(fun);
        status=!value || beam_fun_arity(value)!=0 || !is_nil(arguments)?BEAM_PROCESS_REFUSED:
            beam_task_spawn_fun_linked_locked(p->world,p,fun,link,&pid);
    } else status=beam_task_spawn_mfa_linked_locked(p->world,p,&start,link,&pid);
    if(status!=BEAM_PROCESS_READY) { beam_link_discard(link); p->status=status; return THE_NON_VALUE; }
    return pid;
}
/* erlang:spawn_monitor/3's local MFA startup, with the same prepublication
 * monitor/task transaction as the fun wrapper. No child executes on this stack. */
Eterm beam_bif_spawn_monitor_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; BeamSpawnMfa start;
    if(!spawn_mfa_input(p,args,&start)) return THE_NON_VALUE;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(p->entry_module->space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t need,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS+3,p->heap_reserved,&need)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if(!beam_heap_reserve(p,need,3)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm parent_pid; BeamProcessStatus status=beam_process_identity(p,&parent_pid);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter); p->htop+=BEAM_REF_WORDS;
    BeamMonitor *monitor; status=beam_monitor_prepare(p,ref,&monitor);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    /* Reacquire after reserve/GC. Child copying borrows this list without
     * collecting the parent; no fallible acquisition follows PID publication. */
    start.arguments=args[2]; Eterm pid;
    status=beam_task_spawn_mfa_monitored_locked(p->world,p,&start,monitor,&pid);
    if(status!=BEAM_PROCESS_READY) { beam_monitor_discard(monitor); p->status=status; return THE_NON_VALUE; }
    ++p->entry_module->space->reference_counter;
    Eterm result=TUPLE2(p->htop,pid,ref); p->htop+=3; return result;
}
/* Exact spawn_opt/2 fun profile. Option traversal and all parent-side
 * reservations precede monitor/link preparation and runnable publication.
 * This slice supports the ordinary, [monitor], and [link] forms; mixed links
 * plus monitors and scheduler/heap policy options remain an explicit profile
 * refusal, never a silently dropped option. */
Eterm beam_bif_spawn_opt_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost=1;
    const BeamFun *fun=beam_fun(args[0]);
    if(!fun || beam_fun_arity(fun)!=0) goto badarg;
    Eterm tail=args[1]; int monitored=0,linked=0,unsupported=0; size_t count=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++count>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
        Eterm option=CAR(list_val(tail)); tail=CDR(list_val(tail)); ++p->last_native_cost;
        if(option==am_monitor) monitored=1;
        else if(option==am_link) linked=1;
        else if(is_atom(option)) {
            BeamBeamBytes name;
            if(beam_atoms_name(p->entry_module->space->atoms,option,&name)!=BEAM_ATOM_OK) goto badarg;
            static const char *valid_atoms[]={"sensitive","async_dist"}; int valid=0;
            for(size_t i=0;i<sizeof(valid_atoms)/sizeof(*valid_atoms);++i)
                if(name.size==strlen(valid_atoms[i]) && !memcmp(name.data,valid_atoms[i],name.size)) valid=1;
            if(!valid) goto badarg;
            unsupported=1;
        } else if(is_tuple(option)) {
            Eterm *tuple=tuple_val(option);
            if(arityval(tuple[0])!=2 || !is_atom(tuple[1])) goto badarg;
            BeamBeamBytes key; if(beam_atoms_name(p->entry_module->space->atoms,tuple[1],&key)!=BEAM_ATOM_OK) goto badarg;
            static const char *valid_keys[]={"priority","fullsweep_after","min_heap_size","min_bin_vheap_size","max_heap_size","message_queue_data","scheduler"}; int valid=0;
            for(size_t i=0;i<sizeof(valid_keys)/sizeof(*valid_keys);++i)
                if(key.size==strlen(valid_keys[i]) && !memcmp(key.data,valid_keys[i],key.size)) valid=1;
            if(!valid) goto badarg;
            unsupported=1;
        } else goto badarg;
    }
    if(!is_nil(tail)) goto badarg;
    if(unsupported || (monitored&&linked)) goto refused;
    if(!p->world || !p->running) goto refused;
    if(!monitored && !linked) {
        Eterm pid; BeamProcessStatus status=beam_task_spawn_fun_locked(p->world,p,args[0],&pid);
        if(status!=BEAM_PROCESS_READY) { p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE; }
        return pid;
    }
    if(linked) {
        BeamLink *link; BeamProcessStatus status=beam_link_prepare(p,&link);
        if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
        Eterm pid; status=beam_task_spawn_fun_linked_locked(p->world,p,args[0],link,&pid);
        if(status!=BEAM_PROCESS_READY) { beam_link_discard(link); p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE; }
        return pid;
    }
    if(p->entry_module->space->reference_counter==UINT64_MAX) goto limit;
    size_t need,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS+3,p->heap_reserved,&need)) goto limit;
    if(!beam_heap_reserve(p,need,4)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        p->status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT;
        return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm parent_pid; BeamProcessStatus status=beam_process_identity(p,&parent_pid);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    (void)parent_pid;
    Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter); p->htop+=BEAM_REF_WORDS;
    BeamMonitor *monitor; status=beam_monitor_prepare(p,ref,&monitor);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm pid; status=beam_task_spawn_fun_monitored_locked(p->world,p,args[0],monitor,&pid);
    if(status!=BEAM_PROCESS_READY) { beam_monitor_discard(monitor); p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE; }
    ++p->entry_module->space->reference_counter;
    Eterm result=TUPLE2(p->htop,pid,ref); p->htop+=3; return result;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
refused: p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
limit: p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_opt_5(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    if(!is_atom(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(args[0]==p->entry_module->space->node_name)
        return beam_bif_spawn_opt_4(p,args+1,instruction);
    BeamSpawnMfa start; if(!spawn_mfa_input(p,args+1,&start)) return THE_NON_VALUE;
    int unsupported=0; Eterm options=args[4];
    while(is_list(options)) {
        BeamAllocDomain *domain=p->entry_module->space->domain;
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost; Eterm option=CAR(list_val(options)); options=CDR(list_val(options));
        if(option==am_monitor || option==am_link) continue;
        if(is_atom(option)) {
            BeamBeamBytes name; if(beam_atoms_name(p->entry_module->space->atoms,option,&name)!=BEAM_ATOM_OK) goto badarg;
            static const char *valid[]={"sensitive","async_dist"}; int found=0;
            for(size_t i=0;i<sizeof(valid)/sizeof(*valid);++i)
                if(name.size==strlen(valid[i]) && !memcmp(name.data,valid[i],name.size)) found=1;
            if(!found) goto badarg; unsupported=1;
        } else if(is_tuple(option)) {
            Eterm *tuple=tuple_val(option);
            if(arityval(tuple[0])!=2 || !is_atom(tuple[1])) goto badarg;
            BeamBeamBytes name; if(beam_atoms_name(p->entry_module->space->atoms,tuple[1],&name)!=BEAM_ATOM_OK) goto badarg;
            static const char *valid[]={"priority","fullsweep_after","min_heap_size","min_bin_vheap_size","max_heap_size","message_queue_data","scheduler"}; int found=0;
            for(size_t i=0;i<sizeof(valid)/sizeof(*valid);++i)
                if(name.size==strlen(valid[i]) && !memcmp(name.data,valid[i],name.size)) found=1;
            if(!found) goto badarg; unsupported=1;
        } else goto badarg;
    }
    if(!is_nil(options)) goto badarg;
    if(unsupported) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_opt",5,
        "erlang:spawn_opt/5 denied: DISTRIBUTION"};
    uint64_t validation_cost=p->last_native_cost;
    Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
    p->last_native_cost+=validation_cost; return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_opt_3(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    if(!is_atom(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(args[0]==p->entry_module->space->node_name)
        return beam_bif_spawn_opt_2(p,args+1,instruction);
    p->last_native_cost=0;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    const BeamFun *fun=beam_fun(args[1]);
    if(!fun || beam_fun_arity(fun)!=0) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    Eterm options=args[2]; int linked=0,monitored=0,unsupported=0;
    while(is_list(options)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost; Eterm option=CAR(list_val(options)); options=CDR(list_val(options));
        if(option==am_monitor) monitored=1;
        else if(option==am_link) linked=1;
        else if(is_atom(option)) {
            BeamBeamBytes name; if(beam_atoms_name(p->entry_module->space->atoms,option,&name)!=BEAM_ATOM_OK) goto badarg;
            static const char *valid[]={"sensitive","async_dist"}; int found=0;
            for(size_t i=0;i<sizeof(valid)/sizeof(*valid);++i)
                if(name.size==strlen(valid[i]) && !memcmp(name.data,valid[i],name.size)) found=1;
            if(!found) goto badarg; unsupported=1;
        } else if(is_tuple(option)) {
            Eterm *tuple=tuple_val(option);
            if(arityval(tuple[0])!=2 || !is_atom(tuple[1])) goto badarg;
            BeamBeamBytes name; if(beam_atoms_name(p->entry_module->space->atoms,tuple[1],&name)!=BEAM_ATOM_OK) goto badarg;
            static const char *valid[]={"priority","fullsweep_after","min_heap_size","min_bin_vheap_size","max_heap_size","message_queue_data","scheduler"}; int found=0;
            for(size_t i=0;i<sizeof(valid)/sizeof(*valid);++i)
                if(name.size==strlen(valid[i]) && !memcmp(name.data,valid[i],name.size)) found=1;
            if(!found) goto badarg; unsupported=1;
        } else goto badarg;
    }
    if(!is_nil(options)) goto badarg;
    if(unsupported || (linked&&monitored)) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    static const BeamCapabilityFailure failure={BEAM_CAPABILITY_DISTRIBUTION,"erlang","spawn_opt",3,
        "erlang:spawn_opt/3 denied: DISTRIBUTION"};
    uint64_t validation_cost=p->last_native_cost;
    Eterm denied=beam_process_deny_capability(p,&failure); (void)denied;
    p->last_native_cost+=validation_cost; return THE_NON_VALUE;
badarg:
    p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
Eterm beam_bif_spawn_opt_4(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!is_atom(args[0]) || !is_atom(args[1])) goto badarg;
    Eterm tail=args[2]; size_t length=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++length>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) goto limit;
        tail=list_val(tail)[1];
    }
    if(!is_nil(tail)) goto badarg;
    Eterm options=args[3]; int monitored=0;
    while(is_list(options)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++p->last_native_cost>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) goto limit;
        Eterm option=list_val(options)[0]; options=list_val(options)[1];
        if(option!=am_monitor) goto refused;
        monitored=1;
    }
    if(!is_nil(options)) goto badarg;
    if(!monitored) goto refused; /* positive spawn_opt/4 result is always {Pid,Ref} */
    if(!p->world || !p->running) goto refused;
    if(args[0]!=am_erlang || args[1]!=am_apply || length!=2) {
        if(p->entry_module->space->reference_counter==UINT64_MAX) goto limit;
        size_t need,before=p->collections,live=(size_t)(args-p->reg)+4;
        if(!beam_size_add(BEAM_REF_WORDS+3,p->heap_reserved,&need) || !beam_heap_reserve(p,need,live)) goto memory;
        if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
        Eterm parent_pid; BeamProcessStatus status=beam_process_identity(p,&parent_pid);
        if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
        Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter); p->htop+=BEAM_REF_WORDS;
        Eterm *uncommitted_heap=p->htop-BEAM_REF_WORDS;
        BeamMonitor *monitor; status=beam_monitor_prepare(p,ref,&monitor);
        if(status!=BEAM_PROCESS_READY) { p->htop=uncommitted_heap; p->status=status; return THE_NON_VALUE; }
        BeamSpawnMfa start={args[0],args[1],args[2],(unsigned)length}; Eterm pid;
        status=beam_task_spawn_mfa_monitored_locked(p->world,p,&start,monitor,&pid);
        if(status!=BEAM_PROCESS_READY) {
            beam_monitor_discard(monitor); p->htop=uncommitted_heap;
            p->status=status==BEAM_PROCESS_INVALID?BEAM_PROCESS_REFUSED:status; return THE_NON_VALUE;
        }
        ++p->entry_module->space->reference_counter;
        Eterm result=TUPLE2(p->htop,pid,ref); p->htop+=3; return result;
    }
    Eterm *first=list_val(args[2]),*second=list_val(first[1]);
    const BeamFun *fun=beam_fun(first[0]);
    if(!is_nil(second[0]) || !fun || beam_fun_arity(fun)!=0) goto refused;
    if(p->entry_module->space->reference_counter==UINT64_MAX) goto limit;
    size_t need,before=p->collections;
    if(!beam_size_add(BEAM_REF_WORDS+3,p->heap_reserved,&need) || !beam_heap_reserve(p,need,(size_t)(args-p->reg)+4)) goto memory;
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm parent_pid;
    BeamProcessStatus status=beam_process_identity(p,&parent_pid);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm ref=beam_reference_write(p->htop,p->entry_module->space->reference_counter); p->htop+=BEAM_REF_WORDS;
    BeamMonitor *monitor; status=beam_monitor_prepare(p,ref,&monitor);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    /* Reserve/GC preceded borrowing the reloaded closure and preparing halves.
     * The task attaches both halves before publishing the child's runnable link. */
    Eterm pid;
    status=beam_task_spawn_fun_monitored_locked(p->world,p,list_val(args[2])[0],monitor,&pid);
    if(status!=BEAM_PROCESS_READY) { beam_monitor_discard(monitor); p->status=status; return THE_NON_VALUE; }
    ++p->entry_module->space->reference_counter; /* no fallible work remains after runnable publication */
    Eterm result=TUPLE2(p->htop,pid,ref); p->htop+=3; return result;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
refused: p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
limit: p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE;
memory: p->status=BEAM_PROCESS_NO_MEMORY; return THE_NON_VALUE;
}
Eterm beam_bif_demonitor_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_boxed(args[0]) || boxed_val(args[0])[0]!=BEAM_REF_HEADER) goto badarg;
    Eterm options=args[1]; int flush=0,info=0;
    while(is_list(options)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++p->last_native_cost>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
        Eterm option=list_val(options)[0]; options=list_val(options)[1];
        if(option==am_flush) flush=1;
        else if(option==am_info) info=1;
        else goto badarg;
    }
    if(!is_nil(options)) goto badarg;
    int removed=beam_monitor_demonitor(p,args[0],flush);
    if(p->status==BEAM_PROCESS_WORK_LIMIT) return THE_NON_VALUE;
    return info?(removed?am_true:am_false):am_true;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
}
/* bif.c:process_flag_2. trap_exit is process-local, not inherited by spawn.
 * Unsupported policies remain refusals until their actual consumers exist. */
Eterm beam_bif_process_flag_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(args[0]==am_trap_exit) {
        if(args[1]!=am_true && args[1]!=am_false) goto badarg;
        Eterm old=(p->flags&F_TRAP_EXIT)?am_true:am_false;
        if(args[1]==am_true) p->flags|=F_TRAP_EXIT;
        else p->flags&=~F_TRAP_EXIT;
        return old;
    }
    if(args[0]==am_error_handler || args[0]==am_priority || args[0]==am_scheduler ||
       args[0]==am_fullsweep_after || args[0]==am_min_heap_size || args[0]==am_min_bin_vheap_size ||
       args[0]==am_max_heap_size || args[0]==am_message_queue_data || args[0]==am_sensitive ||
       args[0]==am_async_dist || args[0]==am_save_calls || args[0]==am_monitor_nodes)
        goto refused;
    if(is_tuple(args[0])) {
        Eterm *tuple=tuple_val(args[0]);
        if(arityval(tuple[0])==2 && tuple[1]==am_monitor_nodes) goto refused;
    }
 badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
 refused: p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
}
Eterm beam_bif_exit_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!is_internal_pid(args[0])) {
        if(is_external_pid(args[0]) || (args[0]&_TAG_IMMED1_MASK)==_TAG_IMMED1_PORT) p->status=BEAM_PROCESS_REFUSED;
        else p->freason=BEAM_EXC_BADARG;
        return THE_NON_VALUE;
    }
    if(!p->world || !p->running) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    BeamProcess *target=beam_pid_lookup(p->entry_module->space->pids,args[0]);
    if(!target) return am_true;
    Eterm from; BeamProcessStatus status=beam_process_identity(p,&from);
    if(status==BEAM_PROCESS_READY) status=beam_exit_signal_send(p,target,from,args[1],BEAM_EXIT_EXPLICIT);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    return am_true;
}
Eterm beam_bif_register_2(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=3;
    BeamProcessStatus status=beam_registry_register(p,args[0],args[1]);
    if(status==BEAM_PROCESS_READY) return am_true;
    if(status==BEAM_PROCESS_EXCEPTION) p->freason=BEAM_EXC_BADARG;
    else p->status=status;
    return THE_NON_VALUE;
}
/* bif.c:whereis_1/unregister_1 and register.c, over the owning namespace. Ports
 * cannot be registered in this profile. Lookup charges each visited bucket
 * entry; distinguish exhaustion from a genuinely absent registration. */
static Eterm registered_name(BeamProcess *p,Eterm name,int remove)
{
    BeamCodeSpace *space=p->entry_module->space;
    p->last_native_cost=1;
    if(!beam_work_domain_charge(space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    if(!is_atom(name)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    BeamProcess *target=beam_registry_lookup(space,name,&p->last_native_cost);
    if(beam_alloc_domain_failure(space->domain)==BEAM_ALLOC_WORK_LIMIT) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    if(!remove) return target?target->identity.id:am_undefined;
    if(!target) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    beam_registry_remove(target);
    return am_true;
}
Eterm beam_bif_registered_0(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)args; (void)pc; Eterm result;
    BeamProcessStatus status=beam_registry_names(p,&result);
    if(status!=BEAM_PROCESS_READY) p->status=status;
    return result;
}
Eterm beam_bif_whereis_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return registered_name(p,args[0],0); }
Eterm beam_bif_unregister_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return registered_name(p,args[0],1); }
/* Native bif.c error_1: retain the supplied reason, with error class and
 * logging/trace flags. This does not admit stacktrace construction or unwind. */
Eterm beam_bif_error_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction;
    p->last_native_cost=1; p->fvalue=args[0]; p->freason=BEAM_EXC_ERROR;
    return THE_NON_VALUE;
}
Eterm beam_bif_throw_1(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction;
    p->last_native_cost=1; p->fvalue=args[0]; p->freason=BEAM_EXC_THROWN;
    return THE_NON_VALUE;
}
/* Complete native error_3 option scan and error_2 fallback. Reserve before
 * borrowing moving list/map operands; args points to registered X slots. */
Eterm beam_bif_error_3(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)instruction; p->last_native_cost=1;
    size_t need,before=p->collections;
    if(!beam_size_add(4,p->heap_reserved,&need) || !beam_heap_reserve(p,need,3)) {
        p->status=BEAM_PROCESS_NO_MEMORY; return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm info=THE_NON_VALUE,list=args[2];
    while(is_list(list)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(++p->last_native_cost>BEAM_MAX_BINARY_BYTES/sizeof(Eterm)) {
            p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE;
        }
        Eterm term=list_val(list)[0];
        if(!is_tuple(term)) break;
        Eterm *tuple=tuple_val(term);
        if(arityval(tuple[0])!=2 || tuple[1]!=am_error_info) break;
        info=tuple[2];
        if(!is_boxed(info) || boxed_val(info)[0]!=BEAM_FLATMAP_HEADER) break;
        list=list_val(list)[1];
    }
    if(!is_nil(list)) info=THE_NON_VALUE;
    if(!is_non_value(info)) {
        p->fvalue=TUPLE3(p->htop,args[0],args[1],info); p->htop+=4; p->freason=BEAM_EXC_ERROR_3;
    } else {
        p->fvalue=TUPLE2(p->htop,args[0],args[1]); p->htop+=3; p->freason=BEAM_EXC_ERROR_2;
    }
    return THE_NON_VALUE;
}
Eterm beam_bif_make_ref_0(BeamProcess *p,Eterm *args,const BeamInstr *instruction)
{
    (void)args; (void)instruction;
    p->last_native_cost=1;
    /* Refuse generation wrap, rather than equating a fresh ref with an old
     * value that can still exist. Failure neither consumes an ID nor publishes. */
    if(p->entry_module->space->reference_counter==UINT64_MAX) { p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    size_t before=p->collections,need;
    if(!beam_size_add(BEAM_REF_WORDS,p->heap_reserved,&need) || !beam_heap_reserve(p,need,0)) {
        p->status=BEAM_PROCESS_NO_MEMORY; return THE_NON_VALUE;
    }
    if(p->collections!=before) p->last_native_cost+=p->last_gc_cost;
    Eterm result=beam_reference_write(p->htop,p->entry_module->space->reference_counter++);
    p->htop+=BEAM_REF_WORDS; return result;
}
