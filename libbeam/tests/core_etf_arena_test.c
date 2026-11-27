/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#include "beam_program_internal.h"
#include "process_internal.h"
#include "world_internal.h"
#include "work_budget_internal.h"
#include "alloc_internal.h"
#include "map_hamt.h"
#include "big.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while(0)
static BeamBeamProgram *arena(BeamWorld *w)
{
    void *memory; CHECK(beam_alloc_domain_allocate(w->space->domain,sizeof(BeamBeamProgram),&memory)==BEAM_ALLOC_OK);
    BeamBeamProgram *p=memory; memset(p,0,sizeof(*p)); p->domain=w->space->domain; p->atoms=w->space->atoms; return p;
}
static void composite(Eterm value,int literal)
{
    CHECK(is_tuple(value) && !!is_literal_ptr(value)==literal && arityval(*tuple_val(value))==4);
    Eterm *items=tuple_val(value)+1,list=items[0];
    for(unsigned i=0;i<2;++i) { CHECK(is_list(list) && !!is_literal_ptr(list)==literal && list_val(list)[0]==make_small(97+i)); list=list_val(list)[1]; }
    CHECK(list==NIL && beam_is_big(items[1]) && !!is_literal_ptr(items[1])==literal && beam_big_size(items[1])==2);
    CHECK(boxed_val(items[1])[1]==0 && boxed_val(items[1])[2]==1);
    CHECK(is_boxed(items[2]) && !!is_literal_ptr(items[2])==literal && boxed_val(items[2])[1]==UINT64_C(0x8000000000000000));
    BeamBitstringView view; CHECK(!!is_literal_ptr(items[3])==literal && beam_bitstring_view(items[3],&view) && view.bit_size==800 && !view.bit_offset);
    for(size_t i=0;i<100;++i) CHECK(view.data[i]==(unsigned char)i);
    CHECK(!is_literal_ptr(((BeamSubBits *)boxed_val(items[3]))->orig)==!literal);
}
static void hamt_tags(Eterm value,int literal)
{
    if(is_list(value)) {
        CHECK(!!is_literal_ptr(value)==literal);
        hamt_tags(list_val(value)[0],literal); hamt_tags(list_val(value)[1],literal);
    } else if(is_boxed(value)) {
        CHECK(!!is_literal_ptr(value)==literal && (beam_hamt_is_root(value) || beam_hamt_is_node(value)));
        Eterm *words=boxed_val(value); size_t first=beam_hamt_is_root(value)?2:1;
        for(size_t i=first;i<beam_hamt_boxed_words(words);++i) hamt_tags(words[i],literal);
    }
}
static size_t encoded(unsigned char bytes[256])
{
    const unsigned char prefix[]={131,104,4,107,0,2,97,98,110,9,0,0,0,0,0,0,0,0,0,1,70,128,0,0,0,0,0,0,0,109,0,0,0,100};
    memcpy(bytes,prefix,sizeof(prefix)); for(size_t i=0;i<100;++i) bytes[sizeof(prefix)+i]=(unsigned char)i;
    size_t n=sizeof(prefix)+100; bytes[n]=255; return n;
}
static BeamProcess *process(BeamWorld *w,BeamCodeModule *module)
{
    Eterm name,arg=NIL; BeamCodeEntry *entry; BeamProcess *p;
    CHECK(beam_atoms_find(w->space->atoms,"identity",8,&name)==BEAM_ATOM_OK);
    CHECK(beam_code_entry_acquire(w->space,module->name,name,1,&entry)==BEAM_CODE_OK);
    CHECK(beam_process_create(entry,&arg,1,256,&p)==BEAM_PROCESS_READY); beam_code_entry_release(entry); return p;
}
static void ownership(BeamWorld *w,BeamCodeModule *module,const unsigned char *bytes,size_t size)
{
    size_t baseline=w->space->domain->current;
    for(unsigned literal=0;literal<2;++literal) {
        BeamBeamProgram *a=arena(w); BeamBeamReader reader={bytes,size+1,0}; Eterm root;
        CHECK(beam_pdecode_etf(a,&reader,&root,literal?BEAM_ETF_LITERAL:BEAM_ETF_TEMPORARY) && reader.pos==size);
        composite(root,literal);
        if(!literal) {
            BeamProcess *p=process(w,module); size_t words;
            CHECK(beam_flat_size(w->space->domain,root,&words) && beam_heap_reserve(p,words,MAX_REG));
            p->reg[0]=beam_copy_flat(root,&p->htop,&p->off_heap); CHECK(!is_non_value(p->reg[0]));
            beam_beam_program_destroy(a); a=NULL;
            CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY); composite(p->reg[0],0);
            CHECK(beam_process_run(p,100,1000)==BEAM_PROCESS_DONE); composite(beam_process_result(p),0); beam_process_destroy(p);
        }
        beam_beam_program_destroy(a); CHECK(w->space->domain->current==baseline);
    }
    /* Atom writes stay pending; parsing alone does not intern or publish them. */
    const unsigned char atom[]={131,119,5,'f','r','e','s','h'};
    BeamBeamProgram *a=arena(w); BeamBeamReader reader={atom,sizeof(atom),0}; Eterm root; size_t atoms=beam_atoms_count(w->space->atoms);
    CHECK(beam_pdecode_etf(a,&reader,&root,BEAM_ETF_TEMPORARY) && root==THE_NON_VALUE && a->name_count==1 && beam_atoms_count(w->space->atoms)==atoms);
    beam_beam_program_destroy(a);
    unsigned char map[138]={131,116,0,0,0,33};
    for(unsigned i=0;i<33;++i) { map[6+4*i]=97; map[7+4*i]=(unsigned char)i; map[8+4*i]=97; map[9+4*i]=(unsigned char)(i+1); }
    for(unsigned literal=0;literal<2;++literal) {
        a=arena(w); reader=(BeamBeamReader){map,sizeof(map),0};
        CHECK(beam_pdecode_etf(a,&reader,&root,literal?BEAM_ETF_LITERAL:BEAM_ETF_TEMPORARY) && beam_pvalidate_maps(a,NULL));
        hamt_tags(root,(int)literal);
        if(!literal) {
            BeamProcess *p=process(w,module); size_t words; CHECK(beam_flat_size(w->space->domain,root,&words) && beam_heap_reserve(p,words,MAX_REG));
            p->reg[0]=beam_copy_flat(root,&p->htop,&p->off_heap); CHECK(!is_non_value(p->reg[0])); beam_beam_program_destroy(a); a=NULL;
            CHECK(beam_process_collect(p,0)==BEAM_PROCESS_READY); hamt_tags(p->reg[0],0); Eterm value;
            CHECK(beam_hamt_get(p,p->reg[0],make_small(32),&value)==BEAM_HAMT_OK && value==make_small(33)); beam_process_destroy(p);
        }
        beam_beam_program_destroy(a); CHECK(w->space->domain->current==baseline);
    }
}
typedef struct { BeamSystemAllocator backing; size_t left; } Prefix;
static void *allocate(void *context,size_t bytes)
{ Prefix *p=context; if(!p->left) return NULL; --p->left; return p->backing.allocate(p->backing.context,bytes); }
static void release(void *context,void *ptr)
{ Prefix *p=context; p->backing.release(p->backing.context,ptr); }
static void boundaries(BeamWorld *w,const unsigned char *bytes,size_t size)
{
    BeamAllocDomain *d=w->space->domain; size_t baseline=d->current;
    for(size_t n=0;n<size;++n) {
        BeamBeamProgram *a=arena(w); BeamBeamReader reader={bytes,n,0}; Eterm root;
        CHECK(!beam_pdecode_etf(a,&reader,&root,BEAM_ETF_TEMPORARY) && a->error.status==BEAM_BEAM_BAD_FORMAT);
        beam_beam_program_destroy(a); CHECK(d->current==baseline);
    }
    int done=0;
    for(size_t n=0;n<30 && !done;++n) {
        BeamBeamProgram *a=arena(w); BeamBeamReader reader={bytes,size,0}; Eterm root;
        Prefix prefix={d->system,n?n-1:0}; size_t limit=d->limit;
        if(n) d->system=(BeamSystemAllocator){&prefix,allocate,release}; else d->limit=d->current;
        done=beam_pdecode_etf(a,&reader,&root,BEAM_ETF_TEMPORARY); d->system=prefix.backing; d->limit=limit;
        if(!done) CHECK(beam_alloc_domain_failure(d)==(n?BEAM_ALLOC_NO_MEMORY:BEAM_ALLOC_LIMIT));
        else composite(root,0);
        beam_beam_program_destroy(a); beam_alloc_domain_begin_operation(d); CHECK(d->current==baseline);
    }
    CHECK(done); uint64_t required=0;
    for(uint64_t pass=0;pass<=required+1;++pass) {
        BeamBeamProgram *a=arena(w); BeamBeamReader reader={bytes,size,0}; Eterm root;
        BeamWorkBudget *budget=beam_work_budget_create(w); CHECK(budget); uint64_t credit=pass?pass-1:1000000;
        budget->limit=budget->remaining=credit; beam_work_domain_borrow(d,budget);
        int ok=beam_pdecode_etf(a,&reader,&root,BEAM_ETF_TEMPORARY);
        if(!pass) { CHECK(ok); required=credit-budget->remaining; CHECK(required>1 && required<10000); }
        else if(credit<required) CHECK(!ok && beam_alloc_domain_failure(d)==BEAM_ALLOC_WORK_LIMIT);
        else CHECK(ok && !budget->remaining);
        beam_beam_program_destroy(a); beam_work_domain_borrow(d,NULL); beam_work_domain_clear_failure(d); beam_alloc_domain_begin_operation(d);
        beam_work_budget_release(budget); CHECK(d->current==baseline);
    }
}
int main(int argc,char **argv)
{
    FILE *f; CHECK(argc==2 && (f=fopen(argv[1],"rb")) && !fseek(f,0,SEEK_END)); long size=ftell(f); CHECK(size>0 && !fseek(f,0,SEEK_SET));
    unsigned char *image=malloc((size_t)size); CHECK(image && fread(image,1,(size_t)size,f)==(size_t)size && !fclose(f));
    BeamEngine *engine; BeamWorld *w; BeamCodeModule *module; BeamBeamError error;
    CHECK(beam_engine_create(NULL,&engine)==BEAM_ENGINE_OK && beam_world_create(engine,&w)==BEAM_WORLD_OK); beam_engine_enter(engine);
    CHECK(beam_code_load(w->space,image,(size_t)size,&module,&error)==BEAM_CODE_OK); free(image);
    unsigned char bytes[256]; size_t length=encoded(bytes); ownership(w,module,bytes,length); boundaries(w,bytes,length);
    beam_engine_leave(engine); BeamReclamation *r;
    CHECK(beam_world_stop(w,&r)==BEAM_WORLD_OK && beam_reclamation_poll(r)==BEAM_WORLD_OK && beam_reclamation_consume(r)==BEAM_WORLD_OK);
    beam_reclamation_release(r); beam_world_release(w); CHECK(beam_engine_shutdown(engine)==BEAM_ENGINE_OK); beam_engine_release(engine);
    puts("CORE_ETF_ARENA_OK storage_tags=true consumed_length=true pending_atoms=true copied_lifetime=true hamt_gc=true truncations=true allocation_work_prefixes=true balanced=true binary_to_term_admission=false"); return 0;
}
