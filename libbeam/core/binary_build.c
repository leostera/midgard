/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1999-2025. All Rights Reserved.
 * Copyright Ericsson AB 2017-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Owned boundaries for the complete bs_instrs.tab i_bs_create_bin instruction.
 * Native sizing/writers/storage live in their reviewed C transplants; this
 * layer coordinates roots, failure kinds, work and transactional publication.
 */
#include "binary_build.h"
#include "process_internal.h"
#include "big.h"
static Uint byte_cost(size_t bytes) { return (Uint)(bytes/1024+(bytes%1024!=0)); }
static Eterm source(BeamProcess *p,Eterm encoded)
{
    switch(loader_tag(encoded)) {
    case LOADER_X_REG:return p->reg[loader_x_reg_index(encoded)];
    case LOADER_Y_REG:return p->stop[loader_y_reg_index(encoded)];
    default:return encoded;
    }
}
static void collection_cost(BeamProcess *p,size_t before,BeamBinaryBuild *b)
{
    if(p->collections!=before) b->cost+=p->last_gc_cost;
}
static BeamBinaryBuildStatus storage_status(BeamWritableStatus status)
{
    switch(status) {
    case BEAM_WRITABLE_OK:return BEAM_BUILD_OK;
    case BEAM_WRITABLE_NO_MEMORY:return BEAM_BUILD_NO_MEMORY;
    case BEAM_WRITABLE_LIMIT:return BEAM_BUILD_LIMIT;
    case BEAM_WRITABLE_NOT_UNIQUE:case BEAM_WRITABLE_INVALID:case BEAM_WRITABLE_TYPE:return BEAM_BUILD_REFUSED;
    default:return BEAM_BUILD_INVALID;
    }
}
BeamBinaryBuildStatus beam_binary_build_begin(BeamProcess *p,const Uint *words,size_t count,
                                         size_t alloc,size_t live,BeamBinaryBuild *b)
{
    if(!p || !b) return BEAM_BUILD_INVALID;
    *b=(BeamBinaryBuild){.domain=p->entry_module->space->domain,
        .result=THE_NON_VALUE,.float_info=NIL,.status=BEAM_BUILD_INVALID};
    if(live>MAX_REG || alloc>UINT32_MAX) return b->status;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1+3*(count/5)))
        return b->status=BEAM_BUILD_NO_MEMORY;
    BeamBinaryRegisters registers={p->reg,live,p->stop,(size_t)(p->hend-p->stop)};
    BeamBinarySizeResult sized=beam_binary_size(registers,words,count,8u*(size_t)BEAM_MAX_BINARY_BYTES);
    /* Sizing preflight and sizing/writing scans are all bounded by the native
     * descriptor count. Work is conservative, not a hard-latency guarantee. */
    if(sized.status==BEAM_BINARY_SIZE_INVALID) return b->status;
    b->cost=1+3*(count/5);
    if(sized.status==BEAM_BINARY_SIZE_GUEST_ERROR) {
        b->failure=sized.as.failure; return b->status=BEAM_BUILD_GUEST_ERROR;
    }
    if(sized.status==BEAM_BINARY_SIZE_LIMIT) return b->status=BEAM_BUILD_LIMIT;
    size_t bits=sized.as.bits,before; BeamWritableStatus status;
    /* Bounded complete segment writes and dead-register initialization. */
    if(!beam_work_domain_charge(p->entry_module->space->domain,
        beam_work_bulk_units((bits+7)/8)+beam_work_bulk_units(MAX_REG-live))) return b->status=BEAM_BUILD_NO_MEMORY;
    b->cost+=byte_cost((bits+7)/8);
    /* The verifier proves no operand needs these slots. Retire physical dead
     * aliases before private uniqueness checking, not just on a lucky GC. */
    b->cost+=byte_cost((MAX_REG-live)*sizeof(Eterm));
    for(size_t i=live;i<MAX_REG;++i) p->reg[i]=NIL;
    if(words[0]==BEAM_BSC_PRIVATE_APPEND) {
        BeamBinarySource location;
        if(loader_tag(words[3])==LOADER_X_REG) location=(BeamBinarySource){BEAM_BINARY_SOURCE_X,loader_x_reg_index(words[3])};
        else if(loader_tag(words[3])==LOADER_Y_REG) location=(BeamBinarySource){BEAM_BINARY_SOURCE_Y,loader_y_reg_index(words[3])};
        else return b->status;
        before=p->collections;
        int reserved=beam_heap_reserve(p,alloc,live); collection_cost(p,before,b);
        if(!reserved) return b->status=BEAM_BUILD_NO_MEMORY;
        p->heap_reserved=alloc;
        /* Conservative scan charge includes real allocated term positions and
         * all physical roots; dead compound aliases may still refuse. */
        b->cost+=1+(MAX_REG+(size_t)(p->htop-p->heap)+(size_t)(p->hend-p->stop))/16;
        before=p->collections;
        status=beam_writable_private_append(p,location,bits,&b->writer,&b->result);
    } else if(words[0]==BEAM_BSC_APPEND) {
        before=p->collections;
        status=beam_writable_append(p,source(p,words[3]),bits,alloc,(unsigned)words[1],&b->writer,&b->result);
        if(status==BEAM_WRITABLE_TYPE || status==BEAM_WRITABLE_UNIT) {
            b->failure=(BeamBinaryFailure){BEAM_BSC_APPEND,words[2]>>3,am_badarg,
                status==BEAM_WRITABLE_TYPE?am_type:am_unit,source(p,words[3])};
            return b->status=BEAM_BUILD_GUEST_ERROR;
        }
    } else {
        before=p->collections;
        status=beam_binary_begin(p,bits,alloc,&b->writer,&b->result);
    }
    collection_cost(p,before,b); b->cost+=byte_cost(p->last_binary_bytes);
    b->status=storage_status(status);
    if(b->status==BEAM_BUILD_OK) {
        p->heap_reserved=alloc;
        b->expected=b->writer.offset+bits; /* bounded prefix + build from storage preflight */
    }
    return b->status;
}
BeamBinaryBuildStatus beam_binary_build_raise(BeamProcess *p,BeamBinaryBuild *b)
{
    if(b->status!=BEAM_BUILD_GUEST_ERROR) return b->status;
    Uint reason;
    if(b->failure.reason==am_badarg) reason=BEAM_EXC_BADARG;
    else if(b->failure.reason==am_system_limit) reason=BEAM_EXC_SYSTEM_LIMIT;
    else return b->status=BEAM_BUILD_INVALID;
    /* Error allocation may move roots and release abandoned backing. Expire
     * the construction borrow before it happens; never read result again. */
    b->writer=(BeamBitWriter){0}; b->result=THE_NON_VALUE;
    size_t before=p->collections;
    BeamAllocStatus status=beam_binary_error_prepare(p,b->failure.kind,b->failure.segment,
        reason,b->failure.info,b->failure.value);
    b->failure.value=THE_NON_VALUE; collection_cost(p,before,b); ++b->cost;
    if(status==BEAM_ALLOC_NO_MEMORY) b->status=BEAM_BUILD_NO_MEMORY;
    else if(status!=BEAM_ALLOC_OK) b->status=BEAM_BUILD_INVALID;
    return b->status;
}
BeamBinaryBuildStatus beam_binary_build_error(BeamProcess *p,BeamBinaryBuild *b,const Uint *word,
                                         Uint reason,Eterm info,Eterm value)
{
    if(b->status!=BEAM_BUILD_OK) return b->status; /* infrastructure failure is not badarg */
    Eterm atom;
    if(reason==BEAM_EXC_BADARG) atom=am_badarg;
    else if(reason==BEAM_EXC_SYSTEM_LIMIT) atom=am_system_limit;
    else return b->status=BEAM_BUILD_INVALID;
    b->failure=(BeamBinaryFailure){(BeamBinarySegmentKind)word[0],word[2]>>3,atom,info,value};
    b->status=BEAM_BUILD_GUEST_ERROR; return beam_binary_build_raise(p,b);
}
static int written(BeamBinaryBuild *b,BeamBitWriteStatus status)
{
    if(status==BEAM_BITS_OK) return 1;
    if(status==BEAM_BITS_ENVIRONMENT) b->status=BEAM_BUILD_ENVIRONMENT;
    else if(status!=BEAM_BITS_BADARG) b->status=BEAM_BUILD_REFUSED;
    return 0;
}
int beam_build_binary_all(BeamBinaryBuild *b,Eterm value,unsigned unit)
{
    return written(b,beam_bits_put_binary_all(&b->writer,value,unit));
}
int beam_build_binary(BeamBinaryBuild *b,Eterm value,size_t bits)
{
    return written(b,beam_bits_put_binary(&b->writer,value,bits));
}
int beam_build_integer_be(BeamBinaryBuild *b,Eterm value,size_t bits)
{
    if(beam_is_big(value)) b->cost+=1+beam_big_size(value)/16;
    return written(b,beam_bits_put_integer(&b->writer,value,bits,BEAM_BITS_BIG_ENDIAN));
}
int beam_build_integer_le(BeamBinaryBuild *b,Eterm value,size_t bits)
{
    if(beam_is_big(value)) b->cost+=1+beam_big_size(value)/16;
    return written(b,beam_bits_put_integer(&b->writer,value,bits,BEAM_BITS_LITTLE_ENDIAN));
}
int beam_build_utf8(BeamBinaryBuild *b,Eterm value) { return written(b,beam_bits_put_utf8(&b->writer,value)); }
int beam_build_utf16(BeamBinaryBuild *b,Eterm value,Uint flags)
{
    return written(b,beam_bits_put_utf16(&b->writer,value,flags&2?BEAM_BITS_LITTLE_ENDIAN:BEAM_BITS_BIG_ENDIAN));
}
void beam_build_string(BeamBinaryBuild *b,const unsigned char *bytes,size_t count)
{
    if(!written(b,beam_bits_put_string(&b->writer,bytes,count)) && b->status==BEAM_BUILD_OK)
        b->status=BEAM_BUILD_REFUSED; /* strings are loader-owned spans, not guest terms */
}
Eterm beam_build_float(BeamBinaryBuild *b,Eterm value,size_t bits,Uint flags)
{
    // Converting a huge integer can visit all limbs even for a 64-bit output.
    if(beam_is_big(value)) {
        if(!beam_work_domain_charge(b->domain,BEAM_BIG_TO_DOUBLE_FIXED_WORK+beam_big_size(value))) {
            b->status=BEAM_BUILD_NO_MEMORY; return THE_NON_VALUE;
        }
        b->cost+=1+beam_big_size(value)/16;
    }
    BeamBitFloatResult result=beam_bits_put_float(&b->writer,value,bits,flags&2?BEAM_BITS_LITTLE_ENDIAN:BEAM_BITS_BIG_ENDIAN);
    if(written(b,result.status)) return THE_NON_VALUE;
    switch(result.error) {
    case BEAM_FLOAT_TYPE:b->float_info=am_type;break;
    case BEAM_FLOAT_NO_FLOAT:b->float_info=am_no_float;break;
    case BEAM_FLOAT_SIZE:b->float_info=am_invalid;return make_small(bits);
    default:break; /* infrastructure failure, never guest error preparation */
    }
    return value;
}
int beam_build_is_bitstring(Eterm value)
{
    BeamBitstringView view; return beam_bitstring_view(value,&view);
}
