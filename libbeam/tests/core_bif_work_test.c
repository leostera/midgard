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
/* Fixtures export copy/1 (or --entry NAME) and identity/1. Both must
 * return the exact input binary; no guest execution is substituted here. */
static unsigned char payload[32768];
static BeamBytesView text(const char *s) { return (BeamBytesView){(const unsigned char *)s,strlen(s)}; }
static void tick(void) { struct timespec delay={0,1000000}; nanosleep(&delay,NULL); }
static BeamWorld *make(BeamEngine *engine,BeamBytesView beam,uint64_t credit)
{
    BeamWorld *world; BeamResourceOverrides limits={.has_work=1,.invocation_work=credit};
    CHECK(beam_world_create_with_overrides(engine,&limits,&world)==BEAM_WORLD_OK);
    BeamWorldLoadReport report={0}; BeamWorldStatus loaded=beam_world_load_report(world,beam,&report);
    if(loaded!=BEAM_WORLD_OK) fprintf(stderr,"load status=%d stage=%s offset=%zu\n",loaded,report.stage?report.stage:"unknown",report.offset);
    CHECK(loaded==BEAM_WORLD_OK); return world;
}
static BeamCall *invoke(BeamWorld *world,const char *module,const char *function,int start)
{
    BeamCall *call; BeamBytesView input={payload,sizeof(payload)};
    CHECK((start?beam_world_start:beam_world_call)(world,text(module),text(function),input,&call)==BEAM_WORLD_OK);
    return call;
}
static void result(BeamCall *call,BeamWorldStatus expected)
{
    BeamBytesView out; BeamWorldStatus status=BEAM_WORLD_PENDING;
    for(size_t i=0;i<10000 && status==BEAM_WORLD_PENDING;++i) { status=beam_call_poll(call,&out); if(status==BEAM_WORLD_PENDING) tick(); }
    if(status!=expected) fprintf(stderr,"status=%d expected=%d\n",status,expected);
    CHECK(status==expected);
    if(expected==BEAM_WORLD_OK) CHECK(out.size==sizeof(payload) && !memcmp(out.data,payload,sizeof(payload)));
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
    const char *operation="copy"; int first_error=3;
    if(argc>3 && !strcmp(argv[3],"--entry")) { CHECK(argc>4 && argv[4][0]); operation=argv[4]; first_error=5; }
    FILE *file; long size; CHECK(argc>=3 && (file=fopen(argv[1],"rb")) && !fseek(file,0,SEEK_END));
    size=ftell(file); CHECK(size>0 && !fseek(file,0,SEEK_SET)); unsigned char *bytes=malloc((size_t)size);
    CHECK(bytes && fread(bytes,1,(size_t)size,file)==(size_t)size && !fclose(file));
    for(size_t i=0;i<sizeof(payload);++i) payload[i]=(unsigned char)(i*37);
    BeamBytesView beam={bytes,(size_t)size}; BeamEngine *engine; CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK);
    BeamWorld *peer=make(engine,beam,1000000); BeamCall *peer_call=invoke(peer,argv[2],"identity",1);
    BeamWorld *world=make(engine,beam,1000000); BeamCall *call=invoke(world,argv[2],operation,1);
    result(call,BEAM_WORLD_OK); result(peer_call,BEAM_WORLD_OK); consume(peer_call);
    uint64_t cost=1000000-remaining(call); CHECK(cost>1 && cost<1000000);
    fprintf(stderr,"native %s units=%llu\n",argv[2],(unsigned long long)cost);
    consume(call); retire(world);
    for(unsigned below=0;below<2;++below) {
        world=make(engine,beam,cost-below); call=invoke(world,argv[2],operation,1);
        result(call,below?BEAM_WORLD_WORK_LIMIT:BEAM_WORLD_OK); CHECK(remaining(call)==0); consume(call);
        call=invoke(world,argv[2],"identity",0); result(call,BEAM_WORLD_OK); consume(call); retire(world);
        peer_call=invoke(peer,argv[2],operation,0); result(peer_call,BEAM_WORLD_OK); consume(peer_call);
    }
    for(int i=first_error;i<argc;++i) {
        peer_call=invoke(peer,argv[2],argv[i],0); result(peer_call,BEAM_WORLD_EXCEPTION); consume(peer_call);
        peer_call=invoke(peer,argv[2],operation,0); result(peer_call,BEAM_WORLD_OK); consume(peer_call);
    }
    retire(peer); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine); free(bytes);
    printf("CORE_BIF_WORK_OK module=%s units=%llu real_worker=true exact_threshold=true one_below=true private_reuse=true peer_survival=true reclaimed=true\n",argv[2],(unsigned long long)cost);
    return 0;
}
