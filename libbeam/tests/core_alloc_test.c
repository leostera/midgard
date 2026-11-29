/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "alloc_internal.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); abort(); } } while (0)

typedef struct {
    size_t calls, fail_at, live;
    void *owned[16];
} Host;
static void *allocate(void *context, size_t size)
{
    Host *host = context;
    void *p;
    if (++host->calls == host->fail_at) return NULL;
    p = malloc(size);
    CHECK(p && host->live < 16);
    host->owned[host->live++] = p;
    return p;
}
static void release(void *context, void *p)
{
    Host *host = context;
    size_t i;
    for (i = 0; i < host->live; ++i) {
        if (host->owned[i] == p) {
            host->owned[i] = host->owned[--host->live];
            free(p);
            return;
        }
    }
    CHECK(0); /* wrong allocator, interior pointer or repeated physical free */
}

static void failure_prefixes(void)
{
    size_t fail;
    for (fail = 1; fail <= 5; ++fail) {
        Host host = {0};
        BeamSystemAllocator system = {&host, allocate, release};
        BeamAllocDomain *domain = NULL;
        void *blocks[4] = {0};
        size_t count = 0;
        BeamAllocStatus status;
        host.fail_at = fail;
        status = beam_alloc_domain_create(&system, &domain);
        CHECK(status == (fail == 1 ? BEAM_ALLOC_NO_MEMORY : BEAM_ALLOC_OK));
        if (status == BEAM_ALLOC_OK) {
            for (;count<4;++count) {
                CHECK(beam_alloc_domain_allocate(domain,17,&blocks[count]) ==
                      (count+2==fail?BEAM_ALLOC_NO_MEMORY:BEAM_ALLOC_OK));
                if(!blocks[count]) break;
            }
            while (count) CHECK(beam_alloc_domain_release(domain, blocks[--count]) == BEAM_ALLOC_OK);
            CHECK(beam_alloc_domain_destroy(domain) == BEAM_ALLOC_OK);
        } else {
            CHECK(fail == 1 && domain == NULL);
        }
        CHECK(host.live == 0);
        /* Real retry with the same allocator context, not a fresh process. */
        host.fail_at = 0;
        CHECK(beam_alloc_domain_create(&system, &domain) == BEAM_ALLOC_OK);
        CHECK(beam_alloc_domain_allocate(domain, 32, &blocks[0]) == BEAM_ALLOC_OK);
        CHECK(beam_alloc_domain_release(domain, blocks[0]) == BEAM_ALLOC_OK);
        CHECK(beam_alloc_domain_destroy(domain) == BEAM_ALLOC_OK && host.live == 0);
    }
}

static void accounted_scopes(void)
{
    Host host={0}; BeamSystemAllocator system={&host,allocate,release};
    BeamAllocDomain *root; BeamAllocDomain a={0},b={0}; void *p,*q; size_t callbacks;
    CHECK(beam_alloc_domain_create(&system,&root)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_scope_init(root,&a,128)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_scope_init(root,&b,256)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_destroy(root)==BEAM_ALLOC_BUSY && host.live==1);
    CHECK(beam_alloc_domain_allocate(&a,1,&p)==BEAM_ALLOC_OK);
    size_t header=beam_alloc_domain_usage(&a).current-1;
    CHECK(header>=sizeof(void *) && header%_Alignof(max_align_t)==0);
    CHECK(beam_alloc_domain_usage(root).current==0); // Shared backing is not double-charged.
    CHECK(beam_alloc_domain_release(&a,p)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_allocate(&a,128-header,&p)==BEAM_ALLOC_OK);
    callbacks=host.calls;
    CHECK(beam_alloc_domain_allocate(&a,1,&q)==BEAM_ALLOC_LIMIT && !q && host.calls==callbacks);
    CHECK(beam_alloc_domain_failure(&a)==BEAM_ALLOC_LIMIT && beam_alloc_domain_usage(&a).current==128);
    CHECK(beam_alloc_domain_allocate(&b,32,&q)==BEAM_ALLOC_OK); void *peer=q;
    memset(peer,0x5a,32);
    CHECK(beam_alloc_domain_release(&a,peer)==BEAM_ALLOC_INVALID); // Peer ownership is unchanged.
    CHECK(beam_alloc_domain_release(&a,p)==BEAM_ALLOC_OK && beam_alloc_domain_usage(&a).current==0);
    CHECK(beam_alloc_domain_usage(&a).peak==128);
    beam_alloc_domain_begin_operation(&a); host.fail_at=host.calls+1;
    CHECK(beam_alloc_domain_allocate(&a,1,&p)==BEAM_ALLOC_NO_MEMORY && !p);
    CHECK(beam_alloc_domain_failure(&a)==BEAM_ALLOC_NO_MEMORY && beam_alloc_domain_usage(&a).current==0);
    host.fail_at=0; beam_alloc_domain_begin_operation(&a);
    CHECK(beam_alloc_domain_allocate(&a,16,&p)==BEAM_ALLOC_OK);
    callbacks=host.calls;
    CHECK(beam_alloc_domain_allocate(&a,SIZE_MAX,&q)==BEAM_ALLOC_LIMIT && !q && host.calls==callbacks);
    CHECK(beam_alloc_domain_release(&a,p)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_allocate(&a,64,&p)==BEAM_ALLOC_OK);
    callbacks=host.calls;
    CHECK(beam_alloc_domain_allocate(&a,64,&q)==BEAM_ALLOC_LIMIT && !q && callbacks==host.calls);
    CHECK(beam_alloc_domain_release(&a,p)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_allocate(&a,64,&p)==BEAM_ALLOC_OK); // Succeeds after old backing is actually freed.
    CHECK(beam_alloc_domain_release(&a,p)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_destroy(&a)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_destroy(&b)==BEAM_ALLOC_BUSY);
    CHECK(beam_alloc_domain_release(&b,&b)==BEAM_ALLOC_INVALID);
    CHECK(((unsigned char *)peer)[31]==0x5a && beam_alloc_domain_usage(&b).current==32+header);
    CHECK(beam_alloc_domain_destroy(root)==BEAM_ALLOC_BUSY);
    CHECK(beam_alloc_domain_release(&b,peer)==BEAM_ALLOC_OK);
    CHECK(beam_alloc_domain_destroy(&b)==BEAM_ALLOC_OK && beam_alloc_domain_destroy(root)==BEAM_ALLOC_OK);
    CHECK(host.live==0);
}
int main(void)
{
    size_t cycle;
    failure_prefixes(); accounted_scopes();
    for (cycle = 0; cycle < 64; ++cycle) {
        Host host = {0};
        BeamSystemAllocator system = {&host, allocate, release};
        BeamAllocDomain *a, *b;
        void *p, *q, *out;
        CHECK(beam_alloc_domain_create(&system, &a) == BEAM_ALLOC_OK);
        CHECK(beam_alloc_domain_create(&system, &b) == BEAM_ALLOC_OK);
        CHECK(a->block_count==0 && b->block_count==0);
        CHECK(beam_alloc_domain_allocate(a, 71, &p) == BEAM_ALLOC_OK);
        CHECK(beam_alloc_domain_allocate(b, 19, &q) == BEAM_ALLOC_OK);
        CHECK(a->block_count==1 && b->block_count==1);
        CHECK((uintptr_t)p % _Alignof(max_align_t) == 0);
        memset(q, 0x5a, 19);
        CHECK(beam_alloc_domain_destroy(a) == BEAM_ALLOC_BUSY && host.live == 4);
        CHECK(beam_alloc_domain_release(b, p) == BEAM_ALLOC_INVALID);
        CHECK(beam_alloc_domain_release(a, (char *)p + 1) == BEAM_ALLOC_INVALID);
        CHECK(a->block_count==1 && b->block_count==1);
        CHECK(beam_alloc_domain_allocate(a, SIZE_MAX, &out) == BEAM_ALLOC_NO_MEMORY && !out);
        CHECK(beam_alloc_domain_allocate(a, 0, &out) == BEAM_ALLOC_INVALID && !out);
        CHECK(beam_alloc_domain_release(a, p) == BEAM_ALLOC_OK && a->block_count==0);
        CHECK(beam_alloc_domain_destroy(a) == BEAM_ALLOC_OK && host.live == 2);
        CHECK(((unsigned char *)q)[18] == 0x5a);
        CHECK(beam_alloc_domain_release(b, q) == BEAM_ALLOC_OK && b->block_count==0);
        CHECK(beam_alloc_domain_destroy(b) == BEAM_ALLOC_OK && host.live == 0);
    }
    {
        BeamAllocDomain *domain;
        BeamSystemAllocator invalid = {0};
        CHECK(beam_alloc_domain_create(&invalid, &domain) == BEAM_ALLOC_INVALID && !domain);
        CHECK(beam_alloc_domain_create(NULL, &domain) == BEAM_ALLOC_OK);
        CHECK(beam_alloc_domain_destroy(domain) == BEAM_ALLOC_OK);
    }
    puts("CORE_ALLOC_OK failure_prefixes=true retry=true peer_survival=true engine_lifecycle=false");
    return 0;
}
