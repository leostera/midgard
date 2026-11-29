/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2020-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Adapted from beam_file.c and beam_types.c. No debug/service singleton roots.
 */
#include "beam_program_internal.h"
#include <stdlib.h>
#define REQUIRE(x) do { if (!(x)) return beam_pfail(p,BEAM_BEAM_BAD_FORMAT); } while (0)
static int64_t signed64(const unsigned char *s) { Uint v=0; unsigned i; for(i=0;i<8;++i) v=(v<<8)|s[i]; return (int64_t)v; }
static int record_atom(BeamBeamProgram *p,BeamTaggedNumber value,BeamBeamBytes *name)
{
    const BeamBeamImageInfo *info=beam_beam_image_info(p->image);
    return value.tag==TAG_a && !value.size && value.word>0 &&
        (Uint)value.word<=info->atom_count &&
        beam_beam_image_atom(p->image,(uint32_t)value.word,name)==BEAM_BEAM_OK;
}
static int record_field_order(const void *left,const void *right)
{
    const BeamRecordField *a=left,*b=right;
    if(a->key!=b->key) return (a->key>b->key)-(a->key<b->key);
    return (a->declaration_order>b->declaration_order)-(a->declaration_order<b->declaration_order);
}
void beam_pbind_records(BeamBeamProgram *p)
{
    for(size_t i=0;i<p->record_count;++i) {
        BeamRecordDefinition *def=&p->records[i];
        def->name=p->file_atoms[def->name];
        for(size_t j=0;j<def->field_count;++j) {
            BeamRecordField *field=&def->fields[j];
            BeamBeamArg *value=&field->default_value;
            field->key=p->file_atoms[field->key];
            switch(value->type) {
            case TAG_a: value->val=(Sint)p->file_atoms[value->val]; break;
            case TAG_n: value->val=NIL; break;
            case TAG_i: value->val=make_small(value->val); break;
            case TAG_q: value->val=(Sint)p->literals[value->val]; break;
            default: break; /* TAG_u denotes an uninitialized field. */
            }
        }
        /* OTP stores native field values in atom-index order, independently
         * of their declaration order in the Recs chunk. */
        qsort(def->fields,def->field_count,sizeof(*def->fields),record_field_order);
    }
}
static int record_definitions(BeamBeamProgram *p,BeamBeamReader *r)
{
    size_t i,j,total=0;
    unsigned opcode;
    BeamTaggedNumber name,exported,list,key,value;
    BeamBeamBytes atom;
    if(p->record_count) {
        p->records=beam_palloc(p,p->record_count,sizeof(*p->records));
        if(!p->records) return 0;
    }
    for(i=0;i<p->record_count;++i) {
        BeamRecordDefinition *def=&p->records[i];
        REQUIRE(beam_reader_u8(r,&opcode) && opcode==genop_call_last_3);
        REQUIRE(beam_reader_tagged(r,&name) && record_atom(p,name,&atom));
        def->name=(uint32_t)name.word;
        REQUIRE(beam_reader_tagged(r,&exported) && record_atom(p,exported,&atom));
        if(atom.size==4 && !memcmp(atom.data,"true",4)) def->exported=1;
        else REQUIRE(atom.size==5 && !memcmp(atom.data,"false",5));
        REQUIRE(beam_reader_tagged(r,&list) && list.tag==TAG_z && list.word==1 && !list.size);
        REQUIRE(beam_reader_tagged(r,&list) && list.tag==TAG_u && !list.size &&
                list.word>=0 && (Uint)list.word<=2*(p->record_field_count-total) &&
                !(list.word&1) && (Uint)list.word/2<=(r->size-r->pos)/2);
        def->field_count=(size_t)list.word/2; total+=def->field_count;
        if(def->field_count) {
            def->fields=beam_palloc(p,def->field_count,sizeof(*def->fields));
            if(!def->fields) return 0;
        }
        for(j=0;j<def->field_count;++j) {
            REQUIRE(beam_reader_tagged(r,&key) && record_atom(p,key,&atom));
            def->fields[j].key=(uint32_t)key.word;
            def->fields[j].declaration_order=j;
            REQUIRE(beam_reader_tagged(r,&value) && !value.size);
            if(value.tag==TAG_a) REQUIRE(record_atom(p,value,&atom));
            else REQUIRE(value.tag==TAG_n || value.tag==TAG_i || value.tag==TAG_u ||
                         (value.tag==TAG_q && value.word>=0 && (Uint)value.word<p->literal_count));
            def->fields[j].default_value=(BeamBeamArg){value.tag,value.word};
        }
    }
    REQUIRE(total==p->record_field_count && r->pos==r->size);
    return 1;
}
int beam_pmetadata(BeamBeamProgram *p)
{
    BeamBeamBytes chunk;
    BeamBeamReader r;
    const BeamBeamImageInfo *info=beam_beam_image_info(p->image);
    uint32_t version,count;
    size_t i;
    p->error.stage="native record header";
    if(beam_beam_image_chunk(p->image,BEAM_BEAM_ID('R','e','c','s'),&chunk)==BEAM_BEAM_OK) {
        r=(BeamBeamReader){chunk.data,chunk.size,0};
        uint32_t fields;
        REQUIRE(beam_reader_u32(&r,&version) && version==0 &&
                beam_reader_u32(&r,&count) && beam_reader_u32(&r,&fields));
        REQUIRE(count<=(r.size-r.pos)/4 && fields<=(r.size-r.pos)/2);
        p->record_count=count; p->record_field_count=fields;
        if(!record_definitions(p,&r)) return 0;
    }
    p->error.stage="types";
    p->type_fallback=1; p->type_count=1;
    if(beam_beam_image_chunk(p->image,BEAM_BEAM_ID('T','y','p','e'),&chunk)==BEAM_BEAM_OK) {
        r=(BeamBeamReader){chunk.data,chunk.size,0};
        REQUIRE(beam_reader_u32(&r,&version));
        if(version==3 || version==4) {
            REQUIRE(beam_reader_u32(&r,&count) && count>=1 && count<=(r.size-r.pos)/2);
            p->types=beam_palloc(p,count,sizeof(*p->types)); if(!p->types) return 0;
            p->type_count=count; p->type_fallback=0;
            for(i=0;i<count;++i) {
                const unsigned char *s;
                unsigned bits, flags;
                BeamBeamType *t=&p->types[i];
                REQUIRE(beam_reader_bytes(&r,2,&s)); bits=((unsigned)s[0]<<8)|s[1];
                if(version==3) {
                    unsigned upper=(bits>>8)&15;
                    if(upper==15) upper=31;
                    bits=((bits<<1)&0xe000)|(upper<<8)|(bits&255);
                }
                REQUIRE(bits!=0); flags=bits&0xe000;
                t->types=(uint16_t)(bits&0x1fff); t->flags=(uint16_t)flags;
                t->min=MAX_SMALL+1; t->max=MIN_SMALL-1; t->unit=1;
                if(flags&0x6000) REQUIRE(t->types&((1<<3)|(1<<5)));
                if(flags&0x2000) { REQUIRE(beam_reader_bytes(&r,8,&s)); t->min=signed64(s); }
                if(flags&0x4000) { REQUIRE(beam_reader_bytes(&r,8,&s)); t->max=signed64(s); }
                if(flags&0x8000) { REQUIRE(t->types&(1<<1)); REQUIRE(beam_reader_bytes(&r,1,&s)); t->unit=(uint16_t)(s[0]+1); }
            }
            REQUIRE(r.pos==r.size && p->types[0].types==0x1fff && p->types[0].min>p->types[0].max);
        }
    }
    if(p->type_fallback) {
        p->types=beam_palloc(p,1,sizeof(*p->types)); if(!p->types) return 0;
        *p->types=(BeamBeamType){0x1fff,0,1,MAX_SMALL+1,MIN_SMALL-1};
    }
    /* Line/Dbgi/Attr/CInf payloads stay opaque in the owned image. This is the
     * explicit no-line-info policy, not a fabricated runtime source location.
     * Unknown Type versions use the upstream ANY fallback. */
    p->error.stage="lambdas";
    if(beam_beam_image_chunk(p->image,BEAM_BEAM_ID('F','u','n','T'),&chunk)==BEAM_BEAM_NOT_FOUND) return 1;
    r=(BeamBeamReader){chunk.data,chunk.size,0};
    REQUIRE(beam_reader_u32(&r,&count) && count==(r.size-r.pos)/24 && (r.size-r.pos)%24==0);
    if(count) { p->lambdas=beam_palloc(p,count,sizeof(*p->lambdas)); if(!p->lambdas) return 0; }
    p->lambda_count=count;
    for(i=0;i<count;++i) {
        BeamBeamLambda *lambda=&p->lambdas[i]; uint32_t atom;
        REQUIRE(beam_reader_u32(&r,&atom) && atom>0 && atom<=info->atom_count);
        lambda->function=atom; /* resolved at the final namespace commit */
        REQUIRE(beam_reader_u32(&r,&lambda->arity) && lambda->arity<=255);
        REQUIRE(beam_reader_u32(&r,&lambda->label) && lambda->label>0 && lambda->label<info->label_count);
        REQUIRE(beam_reader_u32(&r,&lambda->index) && lambda->index<count);
        REQUIRE(beam_reader_u32(&r,&lambda->num_free) && lambda->num_free<=lambda->arity);
        REQUIRE(beam_reader_u32(&r,&lambda->old_uniq));
    }
    return 1;
}
