/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Engine-serialized delayed messages; timer records never borrow guest heaps.
 */
#define _POSIX_C_SOURCE 200809L
#include "timer.h"
#include "world_internal.h"
#include "message.h"
#include "alias.h"
#include "reference.h"
#include "big.h"
#include "work_budget_internal.h"
#include "time_unit.h"
#include "runtime_clock.h"
#include <time.h>

struct BeamTimer {
    struct BeamTimer *next;
    uint64_t deadline_ns, sequence;
    uint32_t reference[3];
    Eterm destination; /* Immediate PID/name; boxed alias terms are never borrowed. */
    BeamAlias *destination_alias;
    BeamMessage *message;
};

static int now_ns(const BeamWorld *world,uint64_t *result)
{ return beam_world_clock_ns(world,0,result); }
static int timeout_milliseconds(Eterm value,uint64_t *milliseconds)
{
    if(is_small(value)) {
        Sint signed_value=signed_val(value);
        if(signed_value<0) return 0;
        *milliseconds=(uint64_t)signed_value; return 1;
    }
    if(!beam_is_big(value) || (*boxed_val(value)&_TAG_HEADER_MASK)==NEG_BIG_SUBTAG) return 0;
    size_t digits=beam_big_size(value);
    if(!digits || digits>1) return -1;
    *milliseconds=boxed_val(value)[1]; return 1;
}
static void fail_status(BeamProcess *p,BeamProcessStatus status)
{
    switch(status) {
    case BEAM_PROCESS_LIMIT: p->status=BEAM_PROCESS_LIMIT; break;
    case BEAM_PROCESS_WORK_LIMIT: p->status=BEAM_PROCESS_WORK_LIMIT; break;
    case BEAM_PROCESS_NO_MEMORY: p->status=BEAM_PROCESS_NO_MEMORY; break;
    default: p->status=status; break;
    }
}
static Eterm schedule(BeamProcess *p,Eterm *args,int start_timer,int absolute)
{
    BeamCodeSpace *space=p->entry_module->space; BeamWorld *world=p->world;
    BeamAllocDomain *domain=space->domain;
    uint64_t milliseconds,now;
    p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    int timeout=timeout_milliseconds(args[0],&milliseconds);
    if(!timeout) goto badarg;
    if(timeout<0) goto limit;
    if(!is_internal_pid(args[1]) && !is_atom(args[1]) && !beam_is_reference(args[1])) {
        if(is_pid(args[1])) goto refused;
        goto badarg;
    }
    if(!world || !p->running || world->phase!=BEAM_WORLD_RUNNING) goto refused;
    if(space->reference_counter==UINT64_MAX || world->next_timer_sequence==UINT64_MAX) goto limit;
    if(!now_ns(world,&now)) { p->status=BEAM_PROCESS_ENVIRONMENT; return THE_NON_VALUE; }
    if(milliseconds>UINT64_MAX/UINT64_C(1000000)) goto limit;
    uint64_t requested_ns=milliseconds*UINT64_C(1000000);
    if(!absolute && requested_ns>UINT64_MAX-now) goto limit;
    uint64_t deadline_ns=absolute?requested_ns:now+requested_ns;
    if(!beam_work_domain_charge(domain,BEAM_REF_WORDS+2)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=BEAM_REF_WORDS+2;
    size_t reserve_words=BEAM_REF_WORDS+(start_timer?4:0),need;
    if(!beam_size_add(reserve_words,p->heap_reserved,&need)) goto limit;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        fail_status(p,cause==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:
            cause==BEAM_ALLOC_NO_MEMORY?BEAM_PROCESS_NO_MEMORY:BEAM_PROCESS_LIMIT);
        return THE_NON_VALUE;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    /* The X-register pointer is stable across GC; read the moved destination
     * and message only after reserving the timer's reference/result footprint. */
    Eterm destination=args[1],payload=args[2],sender;
    BeamAlias *destination_alias=NULL;
    if(beam_is_reference(destination)) {
        destination_alias=beam_alias_lookup(space,destination,&p->last_native_cost);
        if(beam_alloc_domain_failure(domain)==BEAM_ALLOC_WORK_LIMIT) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        if(!destination_alias) goto badarg;
    }
    BeamProcessStatus status=beam_process_identity(p,&sender);
    if(status!=BEAM_PROCESS_READY) { p->status=status; return THE_NON_VALUE; }
    Eterm *top=p->htop;
    Eterm reference=beam_reference_write(p->htop,space->reference_counter); p->htop+=BEAM_REF_WORDS;
    Eterm message_term=payload;
    if(start_timer) { message_term=TUPLE3(p->htop,am_timeout,reference,payload); p->htop+=4; }
    void *memory;
    if(!beam_work_domain_charge(domain,1)) { p->htop=top; p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    status=beam_alloc_domain_allocate(domain,sizeof(BeamTimer),&memory)==BEAM_ALLOC_OK?BEAM_PROCESS_READY:
        beam_alloc_domain_failure(domain)==BEAM_ALLOC_LIMIT?BEAM_PROCESS_LIMIT:
        beam_alloc_domain_failure(domain)==BEAM_ALLOC_WORK_LIMIT?BEAM_PROCESS_WORK_LIMIT:BEAM_PROCESS_NO_MEMORY;
    if(status!=BEAM_PROCESS_READY) { p->htop=top; p->status=status; return THE_NON_VALUE; }
    BeamTimer *timer=memory; memset(timer,0,sizeof(*timer));
    timer->destination=destination_alias?NIL:destination; timer->destination_alias=destination_alias;
    Uint message_cost=0;
    status=beam_message_create(space,message_term,&timer->message,&message_cost);
    p->last_native_cost+=message_cost;
    if(status!=BEAM_PROCESS_READY) {
        beam_release(domain,timer); p->htop=top; p->status=status; return THE_NON_VALUE;
    }
    timer->message->m[2]=sender;
    const BeamOrdinaryRef *ref=beam_reference(reference);
    memcpy(timer->reference,ref->num,sizeof(timer->reference));
    timer->deadline_ns=deadline_ns; timer->sequence=world->next_timer_sequence;
    timer->next=world->timers; world->timers=timer;
    ++world->next_timer_sequence; ++space->reference_counter;
    if(start_timer) p->htop=top+BEAM_REF_WORDS;
    /* The world is running this process; it reports the new deadline to the
     * scheduler when the worker gives it back. */
    return reference;
badarg: p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE;
refused: p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE;
limit: p->status=BEAM_PROCESS_LIMIT; return THE_NON_VALUE;
}
static int parse_absolute_option(BeamProcess *p,Eterm options,int *absolute)
{
    size_t count=0; *absolute=0;
    while(is_list(options)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
        if(++count>64) { p->status=BEAM_PROCESS_LIMIT; return 0; }
        Eterm option=CAR(list_val(options)); options=CDR(list_val(options));
        if(!is_tuple(option)) { p->freason=BEAM_EXC_BADARG; return 0; }
        Eterm *tuple=tuple_val(option);
        if(arityval(tuple[0])!=2 || tuple[1]!=am_abs ||
           (tuple[2]!=am_true && tuple[2]!=am_false)) { p->freason=BEAM_EXC_BADARG; return 0; }
        *absolute=tuple[2]==am_true;
    }
    if(!is_nil(options)) { p->freason=BEAM_EXC_BADARG; return 0; }
    return 1;
}
Eterm beam_bif_send_after_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return schedule(p,args,0,0); }
Eterm beam_bif_start_timer_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return schedule(p,args,1,0); }
Eterm beam_bif_send_after_4(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; int absolute;
    if(!parse_absolute_option(p,args[3],&absolute)) return THE_NON_VALUE;
    return schedule(p,args,0,absolute);
}
Eterm beam_bif_start_timer_4(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; int absolute;
    if(!parse_absolute_option(p,args[3],&absolute)) return THE_NON_VALUE;
    return schedule(p,args,1,absolute);
}

static void destroy_timer(BeamWorld *world,BeamTimer *timer);
static int timer_matches(const BeamTimer *timer,Eterm reference)
{
    const BeamOrdinaryRef *ref=beam_reference(reference);
    return ref && !memcmp(timer->reference,ref->num,sizeof(timer->reference));
}
static Sint remaining_milliseconds(const BeamTimer *timer,uint64_t now)
{
    uint64_t remaining=timer->deadline_ns>now?timer->deadline_ns-now:0;
    return (Sint)(remaining/UINT64_C(1000000));
}
static BeamTimer *find_timer(BeamProcess *p,Eterm reference,BeamTimer ***owner)
{
    BeamTimer **link=&p->world->timers;
    while(*link) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) return NULL;
        ++p->last_native_cost;
        if(timer_matches(*link,reference)) { if(owner) *owner=link; return *link; }
        link=&(*link)->next;
    }
    return NULL;
}
Eterm beam_bif_read_timer_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!beam_reference(args[0])) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(!p->world) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    BeamTimer *timer=find_timer(p,args[0],NULL);
    if(beam_alloc_domain_failure(p->entry_module->space->domain)==BEAM_ALLOC_WORK_LIMIT) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!timer) return am_false;
    uint64_t now; if(!now_ns(p->world,&now)) { p->status=BEAM_PROCESS_ENVIRONMENT; return THE_NON_VALUE; }
    return make_small(remaining_milliseconds(timer,now));
}
static Eterm cancel_timer_sync(BeamProcess *p,Eterm reference,int info)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    if(!beam_reference(reference)) { p->freason=BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if(!p->world) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    BeamTimer **owner=NULL; BeamTimer *timer=find_timer(p,reference,&owner);
    if(beam_alloc_domain_failure(domain)==BEAM_ALLOC_WORK_LIMIT) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    if(!timer) return info?am_false:am_ok;
    uint64_t now; if(!now_ns(p->world,&now)) { p->status=BEAM_PROCESS_ENVIRONMENT; return THE_NON_VALUE; }
    Sint remaining=remaining_milliseconds(timer,now); *owner=timer->next; destroy_timer(p->world,timer);
    return info?make_small(remaining):am_ok;
}
Eterm beam_bif_cancel_timer_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    return cancel_timer_sync(p,args[0],1);
}
static int parse_cancel_options(BeamProcess *p,Eterm options,int *async,int *info)
{
    *async=0; *info=1; size_t count=0;
    while(is_list(options)) {
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
        if(++count>64) { p->status=BEAM_PROCESS_LIMIT; return 0; }
        ++p->last_native_cost;
        Eterm option=CAR(list_val(options)); options=CDR(list_val(options));
        if(!is_tuple(option)) { p->freason=BEAM_EXC_BADARG; return 0; }
        Eterm *tuple=tuple_val(option);
        if(arityval(tuple[0])!=2 || (tuple[2]!=am_true && tuple[2]!=am_false)) {
            p->freason=BEAM_EXC_BADARG; return 0;
        }
        if(tuple[1]==am_async) *async=tuple[2]==am_true;
        else if(tuple[1]==am_info) *info=tuple[2]==am_true;
        else { p->freason=BEAM_EXC_BADARG; return 0; }
    }
    if(!is_nil(options)) { p->freason=BEAM_EXC_BADARG; return 0; }
    return 1;
}
Eterm beam_bif_cancel_timer_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0; int async,info;
    if(!parse_cancel_options(p,args[1],&async,&info)) return THE_NON_VALUE;
    if(async) { p->status=BEAM_PROCESS_REFUSED; return THE_NON_VALUE; }
    return cancel_timer_sync(p,args[0],info);
}

static void unlink_timer(BeamWorld *world,BeamTimer *timer)
{
    BeamTimer **link=&world->timers;
    while(*link && *link!=timer) link=&(*link)->next;
    if(!*link) abort(); *link=timer->next;
}
static void destroy_timer(BeamWorld *world,BeamTimer *timer)
{
    if(timer->message) beam_message_destroy(timer->message);
    beam_release(&world->domain,timer);
}
void beam_timer_cancel_world(BeamWorld *world)
{
    if(!world) return;
    BeamTimer *timer=world->timers; world->timers=NULL;
    while(timer) { BeamTimer *next=timer->next; destroy_timer(world,timer); timer=next; }
}
int beam_timer_world_next_deadline(const BeamWorld *world,uint64_t *out)
{
    if(!world || !out) return 0;
    int found=0;
    for(const BeamTimer *timer=world->timers;timer;timer=timer->next)
        if(!found || timer->deadline_ns<*out) { *out=timer->deadline_ns; found=1; }
    return found;
}
static BeamProcess *destination_process(BeamWorld *world,BeamTimer *timer,BeamAlias **out_alias)
{
    *out_alias=NULL;
    if(timer->destination_alias) {
        BeamAlias *alias=timer->destination_alias;
        if(!alias->active) return NULL;
        *out_alias=alias; return alias->owner;
    }
    if(is_internal_pid(timer->destination)) return beam_pid_lookup(world->space->pids,timer->destination);
    Uint cost=0; return beam_registry_lookup(world->space,timer->destination,&cost);
}
static void expire_timer(BeamWorld *world,BeamTimer *timer)
{
    BeamMessage *message=timer->message; BeamWorkBudget *budget=message->budget;
    BeamAllocDomain *domain=&world->domain; BeamProcess *receiver=NULL;
    beam_alloc_domain_begin_operation(domain); beam_work_domain_borrow(domain,budget);
    BeamAllocStatus cause=BEAM_ALLOC_OK; BeamProcessStatus delivered=BEAM_PROCESS_READY;
    if(!beam_work_domain_charge(domain,1)) cause=BEAM_ALLOC_WORK_LIMIT;
    else {
        BeamAlias *alias=NULL;
        receiver=destination_process(world,timer,&alias);
        cause=beam_alloc_domain_failure(domain);
        if(cause==BEAM_ALLOC_OK && receiver) {
            if(alias && alias->reply) message->reply_alias=alias;
            delivered=beam_message_deliver(receiver,message);
            if(delivered==BEAM_PROCESS_READY) timer->message=NULL;
        }
        if(cause==BEAM_ALLOC_OK && delivered!=BEAM_PROCESS_READY) {
            cause=delivered==BEAM_PROCESS_WORK_LIMIT?BEAM_ALLOC_WORK_LIMIT:
                delivered==BEAM_PROCESS_NO_MEMORY?BEAM_ALLOC_NO_MEMORY:
                delivered==BEAM_PROCESS_LIMIT?BEAM_ALLOC_LIMIT:BEAM_ALLOC_INVALID;
        }
    }
    beam_work_domain_borrow(domain,NULL); beam_work_domain_clear_failure(domain);
    if(cause!=BEAM_ALLOC_OK) {
        if(beam_work_budget_retain(budget)!=BEAM_ALLOC_OK) abort();
        destroy_timer(world,timer);
        if(cause==BEAM_ALLOC_WORK_LIMIT || cause==BEAM_ALLOC_LIMIT || cause==BEAM_ALLOC_NO_MEMORY) {
            BeamTaskStatus status=cause==BEAM_ALLOC_WORK_LIMIT?BEAM_TASK_WORK_LIMIT:
                cause==BEAM_ALLOC_LIMIT?BEAM_TASK_MEMORY_LIMIT:BEAM_TASK_NO_MEMORY;
            beam_task_cancel_family_locked(budget,status);
        } else beam_world_close_for_limit_locked(world);
        beam_work_budget_release(budget);
        return;
    }
    destroy_timer(world,timer);
}
void beam_timer_poll_world(BeamWorld *world)
{
    if(!world->timers) return;
    uint64_t now;
    if(!now_ns(world,&now)) { beam_timer_cancel_world(world); return; }
    for(;;) {
        BeamTimer *due=NULL;
        for(BeamTimer *timer=world->timers;timer;timer=timer->next)
            if(timer->deadline_ns<=now && (!due || timer->deadline_ns<due->deadline_ns ||
               (timer->deadline_ns==due->deadline_ns && timer->sequence<due->sequence))) due=timer;
        if(!due) break;
        unlink_timer(world,due);
        expire_timer(world,due);
        if(world->phase!=BEAM_WORLD_RUNNING) break;
        if(!now_ns(world,&now)) { beam_timer_cancel_world(world); break; }
    }
}
