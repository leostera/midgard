/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#define _POSIX_C_SOURCE 200809L
#include "world_internal.h"
#include "work_budget_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static BeamBytesView text(const char *s) { return (BeamBytesView){(const unsigned char *)s,strlen(s)}; }
static void tick(void) { struct timespec delay={0,1000000}; nanosleep(&delay,NULL); }
static BeamWorld *make(BeamEngine *engine,BeamBytesView beam,uint64_t credit)
{
    BeamWorld *world; BeamResourceOverrides limits={.has_work=1,.invocation_work=credit};
    CHECK(beam_world_create_with_overrides(engine,&limits,&world)==BEAM_WORLD_OK);
    CHECK(beam_world_load(world,beam)==BEAM_WORLD_OK); return world;
}
static BeamCall *invoke(BeamWorld *world,const char *function,int start)
{
    BeamCall *call; CHECK((start?beam_world_start:beam_world_call)(world,text("raise_slice"),text(function),text("payload"),&call)==BEAM_WORLD_OK);
    return call;
}
static void result(BeamCall *call,BeamWorldStatus expected)
{
    BeamBytesView out; BeamWorldStatus status=BEAM_WORLD_PENDING;
    for(size_t i=0;i<10000 && status==BEAM_WORLD_PENDING;++i) { status=beam_call_poll(call,&out); if(status==BEAM_WORLD_PENDING) tick(); }
    if(status!=expected) fprintf(stderr,"status=%d expected=%d\n",status,expected);
    CHECK(status==expected);
    if(expected==BEAM_WORLD_OK) CHECK(out.size==7 && !memcmp(out.data,"payload",7));
}
static uint64_t remaining(BeamCall *call)
{
    BeamEngine *engine=call->world->engine; beam_engine_enter(engine);
    uint64_t credit=call->budget->remaining; beam_engine_leave(engine); return credit;
}
static void consume(BeamCall *call) { CHECK(beam_call_consume(call)==BEAM_WORLD_OK); beam_call_release(call); }
static void retire(BeamWorld *world)
{
    BeamReclamation *r; CHECK(beam_world_stop(world,&r)==BEAM_WORLD_OK);
    for(size_t i=0;i<10000 && beam_reclamation_poll(r)==BEAM_WORLD_PENDING;++i) tick();
    CHECK(beam_reclamation_consume(r)==BEAM_WORLD_OK); beam_reclamation_release(r); beam_world_release(world);
}
int main(int argc,char **argv)
{
    FILE *file; long size; CHECK(argc==2 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    size=ftell(file); CHECK(size>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)size);
    CHECK(bytes && fread(bytes,1,(size_t)size,file)==(size_t)size && !fclose(file));
    BeamBytesView beam={bytes,(size_t)size}; BeamEngine *engine; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    BeamWorld *peer=make(engine,beam,1000000); BeamCall *peer_call=invoke(peer,"identity",1); result(peer_call,BEAM_WORLD_OK); consume(peer_call);
    const char *names[]={"raised_error","raised_exit","raised_throw","plain_throw","fun_frame","monitored","plain_exit"};
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);++i) {
        BeamWorldStatus expected=!strcmp(names[i],"monitored")?BEAM_WORLD_OK:BEAM_WORLD_EXCEPTION;
        BeamWorld *world=make(engine,beam,1000000); BeamCall *call=invoke(world,names[i],1); result(call,expected);
        uint64_t cost=1000000-remaining(call); CHECK(cost>1 && cost<1000000);
        fprintf(stderr,"%s units=%llu\n",names[i],(unsigned long long)cost); consume(call); retire(world);
        world=make(engine,beam,cost); call=invoke(world,names[i],1); result(call,expected); CHECK(remaining(call)==0); consume(call);
        call=invoke(world,"identity",0); result(call,BEAM_WORLD_OK); consume(call); retire(world);
        world=make(engine,beam,cost-1); call=invoke(world,names[i],1); result(call,BEAM_WORLD_WORK_LIMIT); consume(call);
        call=invoke(world,"identity",0); result(call,BEAM_WORLD_OK); consume(call); retire(world);
        peer_call=invoke(peer,"identity",0); result(peer_call,BEAM_WORLD_OK); consume(peer_call);
    }
    retire(peer); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); free(bytes);
    puts("CORE_RAISE_WORK_OK real_worker=true exact_threshold=true one_below=true monitor_causal_work=true private_reuse=true peer_survival=true reclaimed=true");
    return 0;
}
