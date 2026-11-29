/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Selected native Sint_to_buf and big.c:write_big_simple/D_div, base 10.
 * Explicit owned continuation replaces dirty-scheduler handoff. This selects
 * the schoolbook algorithm directly, not an incomplete D&C wrapper/fallback.
 */
#include "decimal.h"
#include "work_budget.h"
#include "big.h"
#include <string.h>
#include <stdlib.h>
/* Native flat-64 digits_per_sint_lookup[10-2] and corresponding power. */
#define DECIMAL_DIGITS_PER_PASS 17
#define DECIMAL_DIVISOR UINT64_C(100000000000000000)
struct BeamDecimal {
    BeamAllocDomain *domain;
    size_t capacity,used,bytes;
    unsigned char *cursor;
    int negative,quick,done;
    Uint digits[];
};
BeamDecimalView beam_decimal_small(Sint value,unsigned char output[BEAM_DECIMAL_SMALL_BYTES])
{
    unsigned char *end=output+BEAM_DECIMAL_SMALL_BYTES,*p=end;
    int sign=value<0; Uint magnitude=sign?-(Uint)value:(Uint)value;
    /* Unsigned magnitude also handles INT64_MIN without signed negation UB. */
    do { *--p=(unsigned char)('0'+magnitude%10); magnitude/=10; } while(magnitude);
    if(sign) *--p='-';
    return (BeamDecimalView){p,(size_t)(end-p)};
}
BeamAllocStatus beam_decimal_create(BeamAllocDomain *domain,Eterm value,BeamDecimal **out)
{
    size_t digits,digit_bytes,bytes,total; BeamDecimal *d; void *memory; BeamAllocStatus status;
    if(!out) return BEAM_ALLOC_INVALID;
    *out=NULL;
    if(!domain || !beam_is_big(value)) return BEAM_ALLOC_INVALID;
    digits=beam_big_size(value);
    if(!digits || digits>BEAM_BIG_ARITY_MAX || !boxed_val(value)[digits]) return BEAM_ALLOC_INVALID;
    /* A 64-bit limb needs <20 decimal characters; one extra byte for sign.
     * Integer-only checked sizing avoids dependence on ambient FP rounding. */
    if(digits>(SIZE_MAX-1)/20 || digits>SIZE_MAX/sizeof(Uint)) return BEAM_ALLOC_NO_MEMORY;
    bytes=digits*20+1; digit_bytes=digits*sizeof(Uint);
    if(digit_bytes>SIZE_MAX-sizeof(*d) || bytes>SIZE_MAX-sizeof(*d)-digit_bytes) return BEAM_ALLOC_NO_MEMORY;
    total=sizeof(*d)+digit_bytes+bytes;
    status=beam_alloc_domain_allocate(domain,total,&memory); if(status!=BEAM_ALLOC_OK) return status;
    d=memory; d->domain=domain; d->capacity=d->used=digits; d->bytes=bytes; d->done=0;
    d->negative=(*boxed_val(value)&_TAG_HEADER_MASK)==NEG_BIG_SUBTAG;
    memcpy(d->digits,boxed_val(value)+1,digit_bytes);
    d->quick=digits==1 && d->digits[0]<DECIMAL_DIVISOR;
    d->cursor=(unsigned char *)(d->digits+digits)+bytes; *out=d; return BEAM_ALLOC_OK;
}
/* Native D_div with x==q and D_EXP=64. Bounded indices replace pointers that
 * the original decrements before the digit allocation at the final iteration. */
static size_t divide(Uint *digits,size_t count,Uint *remainder)
{
    size_t unread=count-1,write=count,result=count; Uint high=digits[unread];
    if(DECIMAL_DIVISOR>high) {
        if(count==1) { *remainder=high; digits[0]=0; return 1; }
        --result; --write;
    }
    do {
        Uint low,quotient,product;
        if(DECIMAL_DIVISOR>high) { assert(unread); low=digits[--unread]; }
        else { low=high; high=0; }
        quotient=(Uint)((((__uint128_t)high<<64)|low)/DECIMAL_DIVISOR);
        product=DECIMAL_DIVISOR*quotient; high=low-product;
        digits[--write]=quotient;
    } while(unread);
    assert(!write); *remainder=high; return result;
}
static void character(BeamDecimal *d,unsigned char value)
{
    /* A violation here is an internal sizing/algorithm error, not malformed
     * guest bytes; input terms have already passed native representation rules. */
    if(d->cursor<=(unsigned char *)(d->digits+d->capacity)) abort();
    *--d->cursor=value;
}
int beam_decimal_step(BeamDecimal *d,size_t word_budget,size_t *work)
{
    size_t used=0; Uint remainder;
    assert(d && word_budget && work);
    while(!d->done && used<word_budget) {
        /* Division must not mutate the retained continuation without credit. */
        if(!beam_work_domain_charge(d->domain,d->used+DECIMAL_DIGITS_PER_PASS+1)) { *work=used; return 0; }
        used+=d->used;
        if(d->quick) { remainder=d->digits[0]; d->done=1; }
        else {
            d->used=divide(d->digits,d->used,&remainder);
            d->done=d->used==1 && !d->digits[0];
        }
        if(d->done) {
            do { character(d,(unsigned char)('0'+remainder%10)); remainder/=10; } while(remainder);
            if(d->negative) character(d,'-');
        } else {
            unsigned i=DECIMAL_DIGITS_PER_PASS;
            while(i--) { character(d,(unsigned char)('0'+remainder%10)); remainder/=10; }
        }
    }
    *work=used; return d->done;
}
BeamDecimalView beam_decimal_view(const BeamDecimal *d)
{
    if(!d || !d->done) return (BeamDecimalView){NULL,0};
    return (BeamDecimalView){d->cursor,(size_t)((const unsigned char *)(d->digits+d->capacity)+d->bytes-d->cursor)};
}
void beam_decimal_destroy(BeamDecimal *d)
{
    if(d && beam_alloc_domain_release(d->domain,d)!=BEAM_ALLOC_OK) abort();
}
