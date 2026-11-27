/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "code_internal.h"
#include <stdio.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
typedef struct { size_t calls,fail,live,bytes; } Memory;
typedef union { max_align_t alignment; size_t size; } Header;
static void *allocate(void *context,size_t size)
{
    Memory *m=context; Header *h;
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
static void repeat_lifetime(void)
{
    Memory m={0}; BeamSystemAllocator cb={&m,allocate,release}; BeamEngine *engine;
    BeamCodeSpace *space; size_t i,steps;
    CHECK(beam_engine_create(NULL,NULL)==BEAM_ENGINE_INVALID);
    CHECK(beam_engine_shutdown(NULL)==BEAM_ENGINE_INVALID && !beam_engine_is_open(NULL));
    beam_engine_release(NULL);
    CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK); steps=m.calls;
    CHECK(!engine->spaces && engine->bifs && beam_engine_is_open(engine));
    CHECK(engine->bifs[BIF_get_module_info_1].f==beam_bif_module_info_1);
    CHECK(engine->bifs[BIF_get_module_info_2].f==beam_bif_module_info_2);
    CHECK(engine->bifs[BIF_splus_2].f==beam_bif_plus_2 && engine->bifs[BIF_splus_2].kind==BIF_KIND_HEAVY);
    CHECK(engine->bifs[BIF_integer_to_binary_1].f==beam_bif_integer_to_binary_1);
    CHECK(engine->bifs[BIF_error_1].f && engine->bifs[BIF_register_2].f);
    CHECK(!engine->bifs[BIF_erts_internal_open_port_2].f); /* identity metadata grants no native capability */
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK && !engine->bifs && !beam_engine_is_open(engine));
    CHECK(m.live==2); /* finite control plus its bookkeeping domain, not execution resources */
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_CLOSED);
    CHECK(beam_code_space_create(engine,&space)==BEAM_CODE_CLOSED && !space);
    beam_engine_release(engine); CHECK(!m.live && !m.bytes);
    for(i=1;i<=steps;++i) {
        m.fail=m.calls+i;
        CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_NO_MEMORY && !engine && !m.live && !m.bytes);
        m.fail=0;
        CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK);
        CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
        CHECK(!m.live && !m.bytes);
    }
    {
        BeamEngine *survivor; size_t live,bytes;
        CHECK(beam_engine_create(&cb,&survivor)==BEAM_ENGINE_OK);
        CHECK(beam_code_space_create(survivor,&space)==BEAM_CODE_OK); live=m.live; bytes=m.bytes;
        for(i=1;i<=steps;++i) {
            m.fail=m.calls+i;
            CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_NO_MEMORY && !engine);
            CHECK(m.live==live && m.bytes==bytes && beam_engine_is_open(survivor) && survivor->spaces==1);
            m.fail=0; CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
            CHECK(m.live==live && m.bytes==bytes);
        }
        CHECK(beam_code_space_destroy(space)==BEAM_CODE_OK); beam_engine_release(survivor);
        CHECK(!m.live && !m.bytes);
    }
    for(i=0;i<32;++i) {
        BeamEngine *peer; size_t live,bytes;
        CHECK(beam_engine_create(&cb,&peer)==BEAM_ENGINE_OK); live=m.live; bytes=m.bytes;
        CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
        CHECK(m.live==live && m.bytes==bytes && beam_engine_is_open(peer));
        beam_engine_release(peer); CHECK(!m.live && !m.bytes);
    }
    cb.release=NULL;
    CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_INVALID && !engine && !m.live);
    printf("CORE_ENGINE_LIFETIME_OK failure_prefixes=%zu repeated=true no_singleton=true no_implicit_world=true\n",steps);
}
static void children_and_failure(void)
{
    Memory m={0}; BeamSystemAllocator cb={&m,allocate,release}; BeamEngine *engine;
    BeamCodeSpace *first,*second; size_t i,steps,live,bytes;
    CHECK(beam_engine_create(&cb,&engine)==BEAM_ENGINE_OK); live=m.live; bytes=m.bytes;
    steps=m.calls; CHECK(beam_code_space_create(engine,&first)==BEAM_CODE_OK); steps=m.calls-steps;
    CHECK(first->engine==engine && engine->spaces==1);
    CHECK(first->natives[0].trampoline.address && first->natives[1].trampoline.address);
    CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_BUSY && beam_engine_is_open(engine));
    CHECK(beam_code_space_destroy(first)==BEAM_CODE_OK && engine->spaces==0);
    CHECK(m.live==live && m.bytes==bytes);
    engine->spaces=SIZE_MAX;
    CHECK(beam_code_space_create(engine,&first)==BEAM_CODE_LIMIT && !first);
    CHECK(m.live==live && m.bytes==bytes); engine->spaces=0;
    for(i=1;i<=steps;++i) {
        m.fail=m.calls+i;
        CHECK(beam_code_space_create(engine,&first)==BEAM_CODE_NO_MEMORY && !first && !engine->spaces);
        CHECK(m.live==live && m.bytes==bytes && beam_engine_is_open(engine)); m.fail=0;
        CHECK(beam_code_space_create(engine,&first)==BEAM_CODE_OK && engine->spaces==1);
        CHECK(beam_code_space_destroy(first)==BEAM_CODE_OK && !engine->spaces);
        CHECK(m.live==live && m.bytes==bytes);
    }
    CHECK(beam_code_space_create(engine,&first)==BEAM_CODE_OK && beam_code_space_create(engine,&second)==BEAM_CODE_OK);
    CHECK(first->atoms!=second->atoms && first->engine==second->engine && engine->spaces==2);
    CHECK(beam_atoms_retain(first->atoms)==BEAM_ATOM_OK);
    CHECK(beam_code_space_destroy(first)==BEAM_CODE_BUSY && engine->spaces==2);
    CHECK(beam_atoms_release(first->atoms)==BEAM_ATOM_OK);
    /* Out-of-order owner drop: no force-free, no catalog loss, no resurrection. */
    beam_engine_release(engine);
    CHECK(!beam_engine_is_open(engine) && engine->bifs && engine->spaces==2);
    { BeamCodeSpace *extra; CHECK(beam_code_space_create(engine,&extra)==BEAM_CODE_CLOSED && !extra); }
    CHECK(beam_code_space_destroy(first)==BEAM_CODE_OK && engine->spaces==1);
    CHECK(beam_code_space_destroy(second)==BEAM_CODE_OK && !m.live && !m.bytes);
    printf("CORE_ENGINE_CHILDREN_OK construction_failure_prefixes=%zu retry_each=true shared_catalog=true deferred_owner_drop=true\n",steps);
}
int main(void)
{
    repeat_lifetime(); children_and_failure(); return 0;
}
