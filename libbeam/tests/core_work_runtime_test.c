/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Actual public-world calls on the shared worker; host never interprets BEAM.
 */
#define _POSIX_C_SOURCE 200809L
#include "world_internal.h"
#include "work_budget_internal.h"
#include "executor.h"
#include "md5.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"CHECK %d: %s\n",__LINE__,#c); abort(); } } while(0)
static BeamBytesView text(const char *s) { return (BeamBytesView){(const unsigned char *)s,strlen(s)}; }
static void tick(void) { struct timespec delay={0,1000000}; nanosleep(&delay,NULL); }
static BeamWorld *make(BeamEngine *engine,BeamBytesView beam,uint64_t work)
{
    BeamWorld *world; BeamResourceOverrides limits={.has_work=1,.invocation_work=work};
    CHECK(beam_world_create_with_overrides(engine,&limits,&world)==BEAM_WORLD_OK);
    BeamWorldStatus loaded=beam_world_load(world,beam);
    if(loaded!=BEAM_WORLD_OK) fprintf(stderr,"fixture load status=%d\n",loaded);
    CHECK(loaded==BEAM_WORLD_OK); return world;
}
static BeamCall *invoke(BeamWorld *world,const char *function,int start)
{
    BeamCall *call=NULL;
    BeamWorldStatus status=(start?beam_world_start:beam_world_call)(world,text("work_slice"),text(function),text("value"),&call);
    if(status!=BEAM_WORLD_OK) fprintf(stderr,"admission %s status=%d\n",function,status);
    CHECK(status==BEAM_WORLD_OK && call); return call;
}
static BeamWorldStatus poll(BeamCall *call,BeamBytesView *out)
{
    for(unsigned i=0;i<10000;++i) {
        BeamWorldStatus status=beam_call_poll(call,out); if(status!=BEAM_WORLD_PENDING) return status;
        tick();
    }
    CHECK(0); return BEAM_WORLD_PENDING;
}
static void consume(BeamCall *call) { CHECK(beam_call_consume(call)==BEAM_WORLD_OK); beam_call_release(call); }
static void retire(BeamWorld *world)
{
    BeamWorldResourceUsage usage; CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK);
    if(!usage.closed) {
        BeamReclamation *r; CHECK(beam_world_stop(world,&r)==BEAM_WORLD_OK);
        for(unsigned i=0;beam_reclamation_poll(r)==BEAM_WORLD_PENDING && i<10000;++i) tick();
        CHECK(beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r);
    }
    beam_world_release(world);
}
static uint64_t remaining(BeamCall *call)
{
    BeamEngine *engine=call->world->engine; beam_engine_enter(engine);
    uint64_t value=call->budget->remaining; beam_engine_leave(engine); return value;
}
static void result(BeamCall *call,const char *expected)
{
    BeamBytesView out; BeamWorldStatus status=poll(call,&out);
    if(status!=BEAM_WORLD_OK) fprintf(stderr,"result expected=%s status=%d remaining=%llu\n",expected,status,(unsigned long long)remaining(call));
    CHECK(status==BEAM_WORLD_OK);
    CHECK(out.size==strlen(expected) && !memcmp(out.data,expected,out.size));
}
static void native_result(BeamCall *call,int decimal)
{
    BeamBytesView out; CHECK(poll(call,&out)==BEAM_WORLD_OK);
    if(!decimal) { CHECK(out.size==5 && !memcmp(out.data,"equal",5)); return; }
    // Independently computed from Python's exact str(2**8192), not guest output.
    static const unsigned char expected[16]={0x8c,0x4b,0x7c,0x19,0x4d,0x66,0xf3,0x0d,0x68,0x61,0xbd,0xe4,0x10,0x41,0xf2,0x35};
    unsigned char digest[16]; erts_md5(out.data,out.size,digest);
    CHECK(out.size==2467 && !memcmp(digest,expected,sizeof(digest)));
}
static uint64_t native_threshold(BeamEngine *engine,BeamBytesView beam,const char *function,int decimal)
{
    BeamWorld *world=make(engine,beam,1000000); BeamCall *call=invoke(world,function,1);
    native_result(call,decimal); uint64_t cost=1000000-remaining(call);
    fprintf(stderr,"native %s units=%llu\n",function,(unsigned long long)cost);
    CHECK(cost>1000 && cost<1000000);
    consume(call); retire(world);
    world=make(engine,beam,cost); call=invoke(world,function,1);
    native_result(call,decimal); CHECK(!remaining(call)); consume(call); retire(world);
    world=make(engine,beam,cost-1); call=invoke(world,function,1); BeamBytesView out;
    CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call);
    call=invoke(world,"pure",0); result(call,"value"); consume(call); retire(world);
    return cost;
}
static uint64_t small_decimal_threshold(BeamEngine *engine,BeamBytesView beam)
{
    BeamWorld *world=make(engine,beam,1000000); BeamCall *call=invoke(world,"native_small_decimal",1);
    result(call,"7"); uint64_t cost=1000000-remaining(call);
    CHECK(cost>100 && cost<1000000); consume(call); retire(world);
    world=make(engine,beam,cost); call=invoke(world,"native_small_decimal",1);
    result(call,"7"); CHECK(!remaining(call)); consume(call); retire(world);
    world=make(engine,beam,cost-1); call=invoke(world,"native_small_decimal",1); BeamBytesView out;
    CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call);
    call=invoke(world,"pure",0); result(call,"value"); consume(call); retire(world);
    return cost;
}
static void float_result(BeamCall *call)
{
    static const unsigned char expected[8]={0x58,0xf0,0,0,0,0,0,0};
    BeamBytesView out; CHECK(poll(call,&out)==BEAM_WORLD_OK);
    CHECK(out.size==sizeof(expected) && !memcmp(out.data,expected,sizeof(expected)));
}
static uint64_t float_threshold(BeamEngine *engine,BeamBytesView beam)
{
    BeamWorld *world=make(engine,beam,1000000); BeamCall *call=invoke(world,"native_big_float_binary",1);
    float_result(call); uint64_t cost=1000000-remaining(call);
    CHECK(cost>100 && cost<1000000); consume(call); retire(world);
    world=make(engine,beam,cost); call=invoke(world,"native_big_float_binary",1);
    float_result(call); CHECK(!remaining(call)); consume(call); retire(world);
    world=make(engine,beam,cost-1); call=invoke(world,"native_big_float_binary",1); BeamBytesView out;
    CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call);
    call=invoke(world,"pure",0); result(call,"value"); consume(call); retire(world);
    return cost;
}
static uint64_t monitor_threshold(BeamEngine *engine,BeamBytesView beam)
{
    BeamWorld *world=make(engine,beam,1000000); BeamCall *call=invoke(world,"monitor_work",1);
    result(call,"value"); uint64_t cost=1000000-remaining(call);
    CHECK(cost>100 && cost<1000000); consume(call); retire(world);
    world=make(engine,beam,cost); call=invoke(world,"monitor_work",1);
    result(call,"value"); CHECK(!remaining(call)); consume(call); retire(world);
    world=make(engine,beam,cost-1); call=invoke(world,"monitor_work",1); BeamBytesView out;
    CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call);
    BeamWorldResourceUsage usage; CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK && !usage.closed);
    call=invoke(world,"pure",0); result(call,"value"); consume(call); retire(world);
    return cost;
}
int main(int argc,char **argv)
{
    if(argc==1) return 0; CHECK(argc==2);
    FILE *file=fopen(argv[1],"rb"); CHECK(file); CHECK(!fseek(file,0,SEEK_END)); long size=ftell(file); CHECK(size>0);
    rewind(file); unsigned char *bytes=malloc((size_t)size); CHECK(bytes);
    CHECK(fread(bytes,1,(size_t)size,file)==(size_t)size && !fclose(file)); BeamBytesView beam={bytes,(size_t)size};
    BeamEngine *engine; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    uint64_t decimal_cost=native_threshold(engine,beam,"native_decimal",1);
    uint64_t equality_cost=native_threshold(engine,beam,"native_equal",0);
    uint64_t small_decimal_cost=small_decimal_threshold(engine,beam);
    uint64_t float_cost=float_threshold(engine,beam);
    uint64_t monitor_cost=monitor_threshold(engine,beam);
    BeamWorld *gc=make(engine,beam,1000000); BeamCall *gc_call=invoke(gc,"gc_wait",1);
    size_t collections=0; uint64_t gc_credit=0; int gc_idle=0;
    for(unsigned i=0;i<10000 && !gc_idle;++i) {
        BeamTaskObservation observed=beam_task_observe(gc_call->task); CHECK(observed.status==BEAM_TASK_PENDING);
        gc_idle=observed.waiting; collections=observed.collections; gc_credit=remaining(gc_call);
        if(!gc_idle) tick();
    }
    CHECK(gc_idle && collections>0 && gc_credit<1000000);
    tick(); CHECK(remaining(gc_call)==gc_credit);
    CHECK(beam_call_cancel(gc_call)==BEAM_WORLD_OK); consume(gc_call); retire(gc);
    BeamWorld *probe=make(engine,beam,1000000); BeamCall *call=invoke(probe,"pure",1); result(call,"value");
    uint64_t pure_cost=1000000-remaining(call); CHECK(pure_cost>1 && pure_cost<1000);
    consume(call); retire(probe);
    BeamWorld *exact=make(engine,beam,pure_cost); call=invoke(exact,"pure",1); result(call,"value");
    CHECK(remaining(call)==0); consume(call); retire(exact);
    BeamWorld *below=make(engine,beam,pure_cost-1); call=invoke(below,"pure",1);
    BeamBytesView out; CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call); retire(below);
    BeamWorld *world=make(engine,beam,20000),*peer=make(engine,beam,20000);
    BeamCall *waiting=invoke(world,"waiting",1); tick(); uint64_t idle=remaining(waiting);
    for(unsigned i=0;i<8;++i) tick(); CHECK(remaining(waiting)==idle);
    call=invoke(world,"loop",0); CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call);
    BeamWorldResourceUsage usage; CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK && !usage.closed);
    call=invoke(world,"pure",0); result(call,"value"); consume(call);
    call=invoke(peer,"pure",1); result(call,"value"); consume(call);
    CHECK(beam_call_cancel(waiting)==BEAM_WORLD_OK && poll(waiting,&out)==BEAM_WORLD_CANCELLED); consume(waiting);
    call=invoke(world,"private_wait",0); CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT); consume(call);
    CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK && !usage.closed);
    call=invoke(world,"background",0);
    // The child's real parent monitor orders its loop after root completion.
    // Observe exhaustion, rather than assuming a wall-clock delay is enough.
    for(unsigned i=0;i<10000 && remaining(call);++i) tick();
    CHECK(!remaining(call)); result(call,"ready"); consume(call);
    CHECK(beam_world_resource_usage(world,&usage)==BEAM_WORLD_OK && !usage.closed);
    /* This witness targets explicit cancellation after registration, not work
     * exhaustion. Give its own finite allowance enough startup headroom as the
     * native export catalog grows; private 4096-unit exhaustion worlds stay intact. */
    BeamWorld *registered=make(engine,beam,1000000);
    call=invoke(registered,"registered_wait",1);
    int escaped=0;
    for(unsigned i=0;i<10000 && !escaped;++i) {
        beam_engine_enter(engine); escaped=call->budget->escaped; beam_engine_leave(engine); if(!escaped) tick();
    }
    if(!escaped || beam_task_observe(call->task).status!=BEAM_TASK_PENDING)
        fprintf(stderr,"registered cancellation witness escaped=%d task_status=%d remaining=%llu\n",escaped,(int)beam_task_observe(call->task).status,(unsigned long long)remaining(call));
    CHECK(escaped && beam_call_cancel(call)==BEAM_WORLD_OK && poll(call,&out)==BEAM_WORLD_CANCELLED); consume(call);
    CHECK(beam_world_resource_usage(registered,&usage)==BEAM_WORLD_OK && usage.closed); retire(registered);
    /* This witness requires registration before the child's finite allowance
     * expires. Catalog growth made 4096 expire while still private (escaped=0).
     * Keep the exact measured boundary and private 4096 cases above unchanged. */
    BeamWorld *unsafe=make(engine,beam,1000000); call=invoke(unsafe,"escaped_wait",1);
    CHECK(poll(call,&out)==BEAM_WORLD_WORK_LIMIT);
    CHECK(beam_world_resource_usage(unsafe,&usage)==BEAM_WORLD_OK);
    if(!usage.closed) {
        beam_engine_enter(engine);
        fprintf(stderr,"escaped exhaustion witness escaped=%d remaining=%llu\n",call->budget->escaped,(unsigned long long)call->budget->remaining);
        beam_engine_leave(engine);
    }
    beam_engine_enter(engine); CHECK(call->budget->escaped && !call->budget->remaining); beam_engine_leave(engine);
    CHECK(usage.closed); consume(call);
    call=invoke(peer,"pure",0); result(call,"value"); consume(call);
    BeamWorld *causal=make(engine,beam,1000000);
    call=invoke(causal,"boot",1); result(call,"boot");
    beam_engine_enter(engine); BeamWorkBudget *birth=call->budget;
    CHECK(beam_work_budget_retain(birth)==BEAM_ALLOC_OK); beam_engine_leave(engine); consume(call);
    BeamCall *noise=invoke(causal,"noise",0); result(noise,"noise"); uint64_t noise_before=remaining(noise);
    call=invoke(causal,"request",0); result(call,"value"); consume(call);
    beam_engine_enter(engine); uint64_t dormant=birth->remaining; beam_engine_leave(engine);
    for(unsigned i=0;i<32;++i) { call=invoke(causal,"request",0); result(call,"value"); consume(call); }
    CHECK(remaining(noise)<noise_before); // Skipped candidate work belongs to its original sender.
    beam_engine_enter(engine); CHECK(birth->remaining==dormant); beam_work_budget_release(birth); beam_engine_leave(engine);
    consume(noise);
    /* Dedicated causal-transfer witness: leave enough for sender completion,
     * but not the receiver's additional 32-KiB host copy. The interval moves
     * with PC-validation work: since native lookup became a range check, about
     * 2000 is too little to admit the sender and 5000 covers the copy, so this
     * sits in the middle. Defaults and exact-threshold tests above stay
     * unchanged. The assertions below require this interval to remain real. */
    BeamWorld *foreign=make(engine,beam,3500); BeamCall *receiver=invoke(foreign,"foreign_wait",1);
    escaped=0;
    for(unsigned i=0;i<10000 && !escaped;++i) {
        beam_engine_enter(engine); escaped=receiver->budget->escaped; beam_engine_leave(engine); if(!escaped) tick();
    }
    CHECK(escaped);
    unsigned char large[32768]; memset(large,0x75,sizeof(large));
    CHECK(beam_world_call(foreign,text("work_slice"),text("deliver"),(BeamBytesView){large,sizeof(large)},&call)==BEAM_WORLD_OK);
    beam_engine_enter(engine);
    BeamWorkBudget *sender_credit=call->budget;
    CHECK(beam_work_budget_retain(sender_credit)==BEAM_ALLOC_OK); beam_engine_leave(engine);
    // Sender completed first; the receiving root later exceeds that sender's
    // remaining credit while copying its actual 32-KiB result to the host.
    result(call,"delivered");
    CHECK(poll(receiver,&out)==BEAM_WORLD_CANCELLED);
    beam_engine_enter(engine);
    CHECK(sender_credit->exhausted && !receiver->budget->exhausted);
    beam_work_budget_release(sender_credit);
    beam_engine_leave(engine);
    consume(receiver); consume(call);
    CHECK(beam_world_resource_usage(foreign,&usage)==BEAM_WORLD_OK && usage.closed);
    retire(foreign); retire(causal); retire(world); retire(unsafe); retire(peer); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); free(bytes);
    printf("CORE_WORK_NATIVE_OK decimal_units=%llu small_decimal_units=%llu big_float_units=%llu equality_units=%llu monitor_units=%llu worker_collections=%zu native_thresholds=true monitor_failure_reuses=true pure_reuse=true execution=shared_worker\n",(unsigned long long)decimal_cost,(unsigned long long)small_decimal_cost,(unsigned long long)float_cost,(unsigned long long)equality_cost,(unsigned long long)monitor_cost,collections);
    printf("CORE_WORK_RUNTIME_OK pure_cost=%llu exact_threshold=true fresh_credit=true private_family_reuse=true idle_unspent=true background_retained=true escaped_retirement=true candidate_sender_charged=true birth_credit_not_borrowed=true foreign_completion_contained=true peer_survives=true execution=shared_worker\n",(unsigned long long)pure_cost);
}
