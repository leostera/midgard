/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Test-only POSIX failure interposition delegates every successful operation to
 * the actual thread library. There is no mock worker or alternate executor.
 */
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "executor.h"
#include "code_internal.h"
#include "binary.h"
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdatomic.h>
#include <time.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static unsigned fail_native,mutexes,conditions,workers;
static void native_function(void *destination,size_t size,const char *name)
{
    void *function=dlsym(RTLD_NEXT,name);
    CHECK(function && size==sizeof(function)); memcpy(destination,&function,size);
}
int pthread_mutex_init(pthread_mutex_t *mutex,const pthread_mutexattr_t *attr)
{
    int (*actual)(pthread_mutex_t *,const pthread_mutexattr_t *); int status;
    if(fail_native==1) return EAGAIN;
    native_function(&actual,sizeof(actual),"pthread_mutex_init"); status=actual(mutex,attr);
    if(!status) ++mutexes; return status;
}
int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    int (*actual)(pthread_mutex_t *); int status;
    native_function(&actual,sizeof(actual),"pthread_mutex_destroy"); status=actual(mutex);
    if(!status) { CHECK(mutexes); --mutexes; } return status;
}
int pthread_cond_init(pthread_cond_t *condition,const pthread_condattr_t *attr)
{
    int (*actual)(pthread_cond_t *,const pthread_condattr_t *); int status;
    if(fail_native==2) return EAGAIN;
    native_function(&actual,sizeof(actual),"pthread_cond_init"); status=actual(condition,attr);
    if(!status) ++conditions; return status;
}
int pthread_cond_destroy(pthread_cond_t *condition)
{
    int (*actual)(pthread_cond_t *); int status;
    native_function(&actual,sizeof(actual),"pthread_cond_destroy"); status=actual(condition);
    if(!status) { CHECK(conditions); --conditions; } return status;
}
int pthread_create(pthread_t *thread,const pthread_attr_t *attr,void *(*start)(void *),void *context)
{
    int (*actual)(pthread_t *,const pthread_attr_t *,void *(*)(void *),void *); int status;
    if(fail_native==3) return EAGAIN;
    native_function(&actual,sizeof(actual),"pthread_create"); status=actual(thread,attr,start,context);
    if(!status) ++workers; return status;
}
int pthread_join(pthread_t thread,void **result)
{
    int (*actual)(pthread_t,void **); int status;
    native_function(&actual,sizeof(actual),"pthread_join"); status=actual(thread,result);
    if(!status) { CHECK(workers); --workers; } return status;
}
typedef struct {
    size_t calls,fail,live,bytes;
    pthread_t host;
    _Atomic size_t worker_allocations;
} Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t size)
{
    Memory *m=context; Header *h;
    if(!pthread_equal(pthread_self(),m->host)) atomic_fetch_add(&m->worker_allocations,1);
    if(++m->calls==m->fail) return NULL;
    h=malloc(sizeof(*h)+size); if(!h) return NULL;
    h->size=size; ++m->live; m->bytes+=size; return h+1;
}
static void release(void *context,void *pointer)
{
    Memory *m=context; Header *h=(Header *)pointer-1;
    CHECK(m->live && m->bytes>=h->size); --m->live; m->bytes-=h->size;
    memset(pointer,0xa5,h->size); free(h);
}
static void native_failure(void)
{
    Memory m={0}; BeamSystemAllocator cb={&m,allocate,release}; BeamEngine *engine;
    unsigned stage; m.host=pthread_self();
    for(stage=1;stage<=2;++stage) {
        fail_native=stage;
        CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_NO_MEMORY && !engine);
        CHECK(!m.live && !m.bytes && !mutexes && !conditions && !workers);
        fail_native=0; CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK);
        /* The Engine mutex, the idle mutex and the one worker's run queue. */
        CHECK(mutexes==3 && conditions==2 && !workers);
        CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK && !mutexes && !conditions);
        beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    }
    puts("CORE_EXECUTOR_COMPONENT_OK mutex_condition_failure_retry=true real_native_cleanup=true execution=false");
}
static BeamCodeModule *load(BeamCodeSpace *space,const char *path)
{
    FILE *f=fopen(path,"rb"); long length; unsigned char *data;
    BeamCodeModule *module; BeamBeamError error; BeamCodeStatus status;
    CHECK(f && !fseek(f,0,SEEK_END)); length=ftell(f);
    CHECK(length>0 && length<8*1024*1024 && !fseek(f,0,SEEK_SET));
    data=malloc((size_t)length); CHECK(data && fread(data,1,(size_t)length,f)==(size_t)length && !fclose(f));
    status=beam_code_load(space,data,(size_t)length,&module,&error); free(data);
    if(status!=BEAM_CODE_OK) fprintf(stderr,"load=%d stage=%s offset=%zu\n",status,error.stage,error.offset);
    CHECK(status==BEAM_CODE_OK); return module;
}
static BeamCodeEntry *entry(BeamCodeSpace *space,BeamCodeModule *module,const char *name)
{
    Eterm function; BeamCodeEntry *result;
    CHECK(beam_atoms_find(space->atoms,name,strlen(name),&function)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(space,module->name,function,1,&result)==BEAM_CODE_OK); return result;
}
static void finish(BeamTask *task,BeamTaskStatus expected)
{
    size_t i;
    /* Polling never executes BEAM. The worker must make independent progress. */
    for(i=0;i<5000 && beam_task_status(task)==BEAM_TASK_PENDING;++i) beam_sleep_ns(1000000);
    CHECK(beam_task_status(task)==expected);
}
static void execute(const char *path,int retain_cancelled)
{
    Memory m={0}; BeamSystemAllocator cb={&m,allocate,release}; BeamEngine *engine;
    BeamCodeSpace *space,*peer; BeamCodeModule *module,*other;
    BeamCodeEntry *identity,*loop,*info,*crash,*peer_identity;
    BeamTask *task,*busy,*answer; size_t calls,live,bytes,i;
    unsigned char input[65]; BeamBitstringView view;
    m.host=pthread_self(); memset(input,0x5a,sizeof(input));
    CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK && beam_code_space_create(engine,&space)==BEAM_CODE_OK);
    CHECK(beam_code_space_create(engine,&peer)==BEAM_CODE_OK && !workers);
    module=load(space,path); other=load(peer,path);
    identity=entry(space,module,"identity"); loop=entry(space,module,"loop");
    info=entry(space,module,"info"); crash=entry(space,module,"crash"); peer_identity=entry(peer,other,"identity");
    live=m.live; bytes=m.bytes; calls=m.calls; fail_native=3;
    CHECK(beam_task_create_binary(engine,identity,input,sizeof(input),&task)==BEAM_ENGINE_NO_MEMORY && !task);
    calls=m.calls-calls; CHECK(!workers && !engine->worker_started && m.live==live && m.bytes==bytes);
    fail_native=0;
    for(i=1;i<=calls;++i) {
        m.fail=m.calls+i;
        CHECK(beam_task_create_binary(engine,identity,input,sizeof(input),&task)==BEAM_ENGINE_NO_MEMORY && !task);
        CHECK(m.live==live && m.bytes==bytes); m.fail=0;
        CHECK(beam_task_create_binary(engine,identity,input,sizeof(input),&task)==BEAM_ENGINE_OK);
        finish(task,BEAM_TASK_DONE); CHECK(beam_bitstring_view(beam_task_result(task),&view));
        CHECK(view.bit_size==sizeof(input)*8 && !memcmp(view.data,input,sizeof(input)));
        beam_task_release(task); CHECK(m.live==live && m.bytes==bytes && workers==1);
    }
    /* Empty-input construction takes task/control/heap allocations. Fail the
     * next, real worker-side collection, then retire and retry on the same worker. */
    m.fail=m.calls+4;
    CHECK(beam_task_create_binary(engine,info,NULL,0,&task)==BEAM_ENGINE_OK);
    finish(task,BEAM_TASK_NO_MEMORY); beam_task_release(task); m.fail=0;
    CHECK(m.live==live && m.bytes==bytes);
    CHECK(beam_task_create_binary(engine,info,NULL,0,&task)==BEAM_ENGINE_OK);
    finish(task,BEAM_TASK_DONE); beam_task_release(task);
    CHECK(m.live==live && m.bytes==bytes);
    {
        BeamEngine *wrong; CHECK(beam_engine_create(NULL,&wrong)==BEAM_ENGINE_OK);
        CHECK(beam_task_create_binary(wrong,identity,NULL,0,&task)==BEAM_ENGINE_INVALID && !task);
        beam_engine_release(wrong);
    }
    CHECK(beam_task_create_binary(engine,loop,NULL,0,&busy)==BEAM_ENGINE_OK);
    CHECK(beam_task_create_binary(engine,peer_identity,input,sizeof(input),&answer)==BEAM_ENGINE_OK);
    memset(input,0,sizeof(input)); finish(answer,BEAM_TASK_DONE);
    CHECK(beam_bitstring_view(beam_task_result(answer),&view) && view.data[0]==0x5a);
    beam_task_cancel(answer); CHECK(beam_task_status(answer)==BEAM_TASK_DONE);
    CHECK(beam_task_status(busy)==BEAM_TASK_PENDING && workers==1);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_BUSY);
    beam_task_release(answer);
    CHECK(beam_task_create_binary(engine,info,NULL,0,&task)==BEAM_ENGINE_OK);
    finish(task,BEAM_TASK_DONE); CHECK(is_list(beam_task_result(task)) && atomic_load(&m.worker_allocations)>0);
    beam_task_release(task);
    CHECK(beam_task_create_binary(engine,crash,NULL,0,&task)==BEAM_ENGINE_OK);
    finish(task,BEAM_TASK_EXCEPTION); CHECK(beam_task_exception(task)!=THE_NON_VALUE); beam_task_release(task);
    /* Parent owner drop does not stop the worker or invalidate retained tasks. */
    CHECK(beam_task_create_binary(engine,peer_identity,input,sizeof(input),&answer)==BEAM_ENGINE_OK);
    beam_engine_enter(engine); beam_code_entry_release(peer_identity); peer_identity=NULL;
    CHECK(beam_code_unload(other)==BEAM_CODE_BUSY); /* task/process, not the entry, retains it */
    beam_engine_leave(engine);
    beam_engine_release(engine); finish(answer,BEAM_TASK_DONE); beam_task_release(answer);
    beam_task_cancel(busy); CHECK(beam_task_status(busy)==BEAM_TASK_CANCELLED); beam_task_cancel(busy);
    if(!retain_cancelled) beam_task_release(busy);
    beam_engine_enter(engine);
    beam_code_entry_release(identity); beam_code_entry_release(loop); beam_code_entry_release(info);
    beam_code_entry_release(crash); beam_code_entry_release(peer_identity);
    CHECK(beam_code_unload(module)==BEAM_CODE_OK && beam_code_space_destroy(space)==BEAM_CODE_OK);
    CHECK(beam_code_unload(other)==BEAM_CODE_OK && beam_code_space_destroy(peer)==BEAM_CODE_OK);
    /* The control borrow defers final Engine destruction until after unlock. */
    beam_engine_leave(engine);
    if(retain_cancelled) {
        /* Engine, idle, run queue; wake, quiet. A worker's waiter is a kqueue on
         * Darwin, and a mutex and condition elsewhere. */
#if defined(__APPLE__)
        CHECK(workers==1 && mutexes==3 && conditions==2);
#else
        CHECK(workers==1 && mutexes==4 && conditions==3);
#endif
        CHECK(beam_task_status(busy)==BEAM_TASK_CANCELLED); beam_task_release(busy);
    }
    CHECK(!m.live && !m.bytes && !mutexes && !conditions && !workers);
    printf("CORE_EXECUTOR_OK real_worker=true shared_between_spaces=true failure_prefixes=%zu copied_input=true native_gc=true worker_oom_retry=true cancellation=true owner_drop_join=true public_calls=false\n",calls);
}
int main(int argc,char **argv)
{
    native_failure();
    if(argc==2) { execute(argv[1],0); execute(argv[1],1); }
    CHECK(argc==1 || argc==2); return 0;
}
