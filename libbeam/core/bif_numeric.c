/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Owned adaptation of erl_arith.c:erts_mixed_plus. Integer digit algorithms
 * remain in big.c. Compute before collection, then publish into the owned heap;
 * no untracked ERTS heap fragments or dangling C operands across collection.
 */
#define _XOPEN_SOURCE 700
#include "process_internal.h"
#include "binary.h"
#include "binary_build.h"
#include "atoms.h"
#include "big.h"
#include "term_compare.h"
#include "time_unit.h"
#include "bit_copy.h"
#include <errno.h>
#include <fenv.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#if defined(__FAST_MATH__) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__)
#error "Native numeric semantics require IEEE floating-point behavior"
#endif
#if defined(__wasm__)
/* WebAssembly has one floating-point environment, round to nearest without
 * traps, so there is nothing to access. */
#elif defined(__clang__)
#pragma STDC FENV_ACCESS ON
#elif defined(__GNUC__)
#pragma GCC optimize ("rounding-math")
#endif
static Eterm fail(BeamProcess *p,Uint reason)
{
    p->freason=reason; return THE_NON_VALUE;
}
static Eterm no_memory(BeamProcess *p)
{
    p->status=BEAM_PROCESS_NO_MEMORY; return THE_NON_VALUE;
}
static Eterm allocation_failure(BeamProcess *p,BeamAllocStatus status)
{
    if(status==BEAM_ALLOC_LIMIT) p->status=BEAM_PROCESS_LIMIT;
    else if(status==BEAM_ALLOC_WORK_LIMIT) p->status=BEAM_PROCESS_WORK_LIMIT;
    else p->status=BEAM_PROCESS_NO_MEMORY;
    return THE_NON_VALUE;
}
static Eterm publish_words(BeamProcess *p,const Eterm *words,size_t count)
{
    Eterm *hp; size_t need,collections=p->collections;
    /* Native arithmetic uses non-collecting heap fragments. The owned adapter
     * instead finishes computation into independent storage before collecting.
     * Preserve pending heap credit and all physically initialized X/Y roots. */
    if(!beam_size_add(count,p->heap_reserved,&need)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(p->entry_module->space->domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    hp=p->htop; memcpy(hp,words,count*sizeof(*hp)); p->htop+=count; return make_boxed(hp);
}
static Eterm integer_arithmetic(BeamProcess *p,Eterm a,Eterm b,int subtract)
{
    Eterm small_a[2],small_b[2],result; Eterm *words;
    BeamAllocDomain *domain=p->entry_module->space->domain; size_t size,bytes; void *memory;
    if(is_small(a) && is_small(b)) {
        Sint sum=signed_val(a)+(subtract?-signed_val(b):signed_val(b));
        if(IS_SSMALL(sum)) return make_small(sum);
        beam_small_to_big(sum,small_a); return publish_words(p,small_a,2);
    }
    if(is_small(a)) {
        if(a==make_small(0) && !subtract) return b;
        a=beam_small_to_big(signed_val(a),small_a);
    }
    if(is_small(b)) {
        if(b==make_small(0)) return a;
        b=beam_small_to_big(signed_val(b),small_b);
    }
    size=beam_big_size(a)>beam_big_size(b)?beam_big_size(a):beam_big_size(b);
    if(size>BEAM_BIG_ARITY_MAX) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    size+=2;
    // Comparison, debug invariant comparison, subtraction and normalization
    // can each visit the full limb span; prepay before independent scratch.
    if(!beam_work_domain_charge(domain,4*size+1)) return no_memory(p);
    if(!beam_size_mul(size,sizeof(Eterm),&bytes) || beam_alloc_domain_allocate(domain,bytes,&memory)!=BEAM_ALLOC_OK) return no_memory(p);
    words=memory; result=subtract?beam_big_minus(a,b,words):beam_big_plus(a,b,words);
    p->last_native_cost=size/16+1; /* native ERTS_ARITH_WORDS_PER_REDUCTION */
    if(is_nil(result)) result=fail(p,BEAM_EXC_SYSTEM_LIMIT);
    else if(beam_is_big(result)) result=publish_words(p,words,beam_big_size(result)+1);
    beam_release(domain,words); return result;
}
static int is_float_term(Eterm term)
{
    return is_boxed(term) && (*boxed_val(term)&_TAG_HEADER_MASK)==FLOAT_SUBTAG;
}
static int number_to_double(Eterm term,double *value)
{
    if(is_small(term)) { *value=(double)signed_val(term); return 1; }
    if(beam_is_big(term)) return beam_big_to_double(term,value)==0;
    if(is_float_term(term)) { memcpy(value,boxed_val(term)+1,sizeof(*value)); return isfinite(*value); }
    return 0;
}
typedef enum { FLOAT_ADD, FLOAT_SUBTRACT, FLOAT_MULTIPLY, FLOAT_DIVIDE } FloatOperation;
static Eterm float_arithmetic(BeamProcess *p,Eterm a,Eterm b,FloatOperation operation)
{
    fenv_t previous; double left,right,sum=0; Eterm words[2]; int valid;
    _Static_assert(sizeof(double)==sizeof(Eterm),"Native flat-64 float payload");
    uint64_t work=1+(beam_is_big(a)?BEAM_BIG_TO_DOUBLE_FIXED_WORK+beam_big_size(a):0)+
        (beam_is_big(b)?BEAM_BIG_TO_DOUBLE_FIXED_WORK+beam_big_size(b):0);
    if(!beam_work_domain_charge(p->entry_module->space->domain,work)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=work;
    /* The host may use another rounding mode or enabled FP traps. This scope
     * never exposes those settings to guest arithmetic, nor changes the host
     * control thread. Restore the worker's environment before any allocation. */
    if(fegetenv(&previous)) goto environment_failure;
    if(fesetenv(FE_DFL_ENV)) { (void)fesetenv(&previous); goto environment_failure; }
    valid=number_to_double(a,&left) && number_to_double(b,&right);
    if(valid) {
        sum=operation==FLOAT_MULTIPLY?left*right:operation==FLOAT_DIVIDE?left/right:
            operation==FLOAT_SUBTRACT?left-right:left+right;
        valid=isfinite(sum);
    }
    if(fesetenv(&previous)) goto environment_failure;
    if(!valid) return fail(p,BEAM_EXC_BADARITH);
    words[0]=_make_header(1,FLOAT_SUBTAG); memcpy(words+1,&sum,sizeof(sum));
    return publish_words(p,words,2);
environment_failure:
    /* Infrastructure refusal is not a false arithmetic guard or bad number. */
    p->status=BEAM_PROCESS_ENVIRONMENT; return THE_NON_VALUE;
}
Eterm beam_mixed_plus(BeamProcess *p,Eterm a,Eterm b)
{
    p->last_native_cost=0;
    if((is_small(a)||beam_is_big(a)) && (is_small(b)||beam_is_big(b))) return integer_arithmetic(p,a,b,0);
    if(is_float_term(a) || is_float_term(b)) return float_arithmetic(p,a,b,FLOAT_ADD);
    return fail(p,BEAM_EXC_BADARITH);
}
Eterm beam_bif_div_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return float_arithmetic(p,args[0],args[1],FLOAT_DIVIDE); }
Eterm beam_bif_plus_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; return beam_mixed_plus(p,args[0],args[1]);
}
Eterm beam_mixed_times(BeamProcess *p,Eterm a,Eterm b)
{
    Eterm small_a[2],small_b[2]; p->last_native_cost=0;
    if(is_float_term(a) || is_float_term(b)) return float_arithmetic(p,a,b,FLOAT_MULTIPLY);
    if(!(is_small(a)||beam_is_big(a)) || !(is_small(b)||beam_is_big(b))) return fail(p,BEAM_EXC_BADARITH);
    if(is_small(a) && is_small(b)) {
        Sint product;
        if(!__builtin_mul_overflow(signed_val(a),signed_val(b),&product)) {
            if(IS_SSMALL(product)) return make_small(product);
            beam_small_to_big(product,small_a); return publish_words(p,small_a,2);
        }
    }
    if(a==make_small(0) || b==make_small(0)) return make_small(0);
    if(is_small(a)) a=beam_small_to_big(signed_val(a),small_a);
    if(is_small(b)) b=beam_small_to_big(signed_val(b),small_b);
    size_t left=beam_big_size(a),right=beam_big_size(b),digits,words,bytes;
    if(!beam_size_add(left,right,&digits) || digits>BEAM_BIG_ARITY_MAX+1) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_size_add(digits,1,&words) || !beam_size_mul(words,sizeof(Eterm),&bytes))
        return allocation_failure(p,BEAM_ALLOC_LIMIT);
    /* Use the native schoolbook base case for all admitted sizes. Prepay
     * every digit product and the initialization/normalization span before
     * scratch allocation; no uncharged quadratic work or borrowed operands
     * survive publication's possible moving collection. */
    uint64_t work=(uint64_t)left*right+2*digits+1;
    BeamAllocDomain *domain=p->entry_module->space->domain; void *memory;
    if(!beam_work_domain_charge(domain,work)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=beam_work_bulk_units(work);
    BeamAllocStatus status=beam_alloc_domain_allocate(domain,bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    Eterm result=beam_big_times(a,b,memory);
    if(is_nil(result)) result=fail(p,BEAM_EXC_SYSTEM_LIMIT);
    else if(beam_is_big(result)) result=publish_words(p,memory,beam_big_size(result)+1);
    beam_release(domain,memory); return result;
}
static int big_is_negative(Eterm value)
{ return (*boxed_val(value)&_TAG_HEADER_MASK)==NEG_BIG_SUBTAG; }
typedef enum { TIME_RATE, TIME_EQUAL_ONLY, TIME_INVALID } TimeUnitKind;
typedef struct { TimeUnitKind kind; Eterm value; } TimeUnit;
static TimeUnit parse_time_unit(BeamProcess *p,Eterm value)
{
    if(is_small(value)) return (TimeUnit){signed_val(value)>0?TIME_RATE:TIME_INVALID,value};
    if(beam_is_big(value)) return (TimeUnit){big_is_negative(value)?TIME_INVALID:TIME_RATE,value};
    if(is_atom(value)) {
        static const struct { const char *name; size_t size; Sint rate; } rates[]={
            {"native",6,BEAM_NATIVE_TIME_UNITS_PER_SECOND},{"perf_counter",12,BEAM_NATIVE_TIME_UNITS_PER_SECOND},
            {"second",6,1},{"millisecond",11,1000},{"microsecond",11,1000000},{"nanosecond",10,1000000000},
            {"seconds",7,1},{"milli_seconds",13,1000},{"micro_seconds",13,1000000},{"nano_seconds",12,1000000000}};
        BeamBeamBytes name;
        if(beam_atoms_name(p->entry_module->space->atoms,value,&name)!=BEAM_ATOM_OK) return (TimeUnit){TIME_INVALID,value};
        for(size_t i=0;i<sizeof(rates)/sizeof(*rates);++i)
            if(name.size==rates[i].size && !memcmp(name.data,rates[i].name,name.size)) return (TimeUnit){TIME_RATE,make_small(rates[i].rate)};
    } else if(is_float_term(value)) {
        Uint bits=boxed_val(value)[1];
        if((bits>>63) || !(bits&UINT64_C(0x7fffffffffffffff))) return (TimeUnit){TIME_INVALID,value};
    }
    /* The pinned erlang.erl tests Unit > 0, not is_integer(Unit). Its exact
     * equal-unit shortcut accepts these positive floats/non-numeric terms.
     * They are NOT rates: every non-identity conversion still raises badarg. */
    return (TimeUnit){TIME_EQUAL_ONLY,value};
}
Eterm beam_bif_convert_time_unit_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; BeamAllocDomain *domain=p->entry_module->space->domain; p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,3)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=3;
    if(!beam_is_integer(args[0])) return fail(p,BEAM_EXC_BADARG);
    TimeUnit from=parse_time_unit(p,args[1]),to=parse_time_unit(p,args[2]);
    if(from.kind==TIME_INVALID || to.kind==TIME_INVALID) return fail(p,BEAM_EXC_BADARG);
    int equal=0; BeamAllocStatus status=beam_term_equal(domain,from.value,to.value,&equal);
    if(status!=BEAM_ALLOC_OK) {
        BeamAllocStatus failure=beam_alloc_domain_failure(domain);
        return allocation_failure(p,failure==BEAM_ALLOC_OK?status:failure);
    }
    if(equal) return args[0];
    if(from.kind!=TIME_RATE || to.kind!=TIME_RATE) return fail(p,BEAM_EXC_BADARG);
    if(args[0]==make_small(0)) return args[0];
    Eterm time_small[2],from_small[2],to_small[2],one_small[2],product_small[2],delta_small[2],numerator_small[2];
    Eterm time=is_small(args[0])?beam_small_to_big(signed_val(args[0]),time_small):args[0];
    Eterm divisor=is_small(from.value)?beam_small_to_big(signed_val(from.value),from_small):from.value;
    Eterm multiplier=is_small(to.value)?beam_small_to_big(signed_val(to.value),to_small):to.value;
    size_t a=beam_big_size(time),b=beam_big_size(multiplier),c=beam_big_size(divisor),product_digits;
    if(!beam_size_add(a,b,&product_digits) || product_digits>BEAM_BIG_ARITY_MAX+1) return fail(p,BEAM_EXC_BADARG);
    int negative=big_is_negative(time);
    size_t numerator_digits=(product_digits>c?product_digits:c)+1;
    size_t product_words=product_digits+1,delta_words=c+2,numerator_words=numerator_digits+1;
    size_t quotient_words=numerator_digits+1,remainder_words=c+1,division_words=numerator_digits+c+1,total,bytes;
    if(!beam_size_add(product_words+delta_words+numerator_words,quotient_words+remainder_words+division_words,&total) ||
       !beam_size_mul(total,sizeof(Eterm),&bytes)) return allocation_failure(p,BEAM_ALLOC_LIMIT);
    /* Bound schoolbook multiplication, the two negative-rounding subtractions,
     * and normalized division before scratch allocation. No borrowed input is
     * used after the final heap reservation. Intermediate size errors map to
     * badarg just like the pinned wrapper's catch; infrastructure does not. */
    uint64_t work=(uint64_t)a*b+2*product_digits+1+
        (negative?4*(uint64_t)(numerator_digits+c)+8:0)+
        5*(uint64_t)(numerator_digits-c+1)*c+8*(uint64_t)(numerator_digits+c)+8;
    if(!beam_work_domain_charge(domain,work)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=beam_work_bulk_units(work);
    Eterm *memory; status=beam_alloc_domain_allocate(domain,bytes,(void **)&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    Eterm *delta=memory+product_words,*numerator_storage=delta+delta_words;
    Eterm *quotient=numerator_storage+numerator_words,*remainder=quotient+quotient_words,*scratch=remainder+remainder_words;
    Eterm product=beam_big_times(time,multiplier,memory),numerator;
    if(is_nil(product)) goto bad_conversion;
    if(negative) {
        Eterm decrement=beam_big_minus(divisor,beam_small_to_big(1,one_small),delta);
        if(is_nil(decrement)) goto bad_conversion;
        if(is_small(decrement)) decrement=beam_small_to_big(signed_val(decrement),delta_small);
        if(is_small(product)) product=beam_small_to_big(signed_val(product),product_small);
        numerator=beam_big_minus(product,decrement,numerator_storage);
        if(is_nil(numerator)) goto bad_conversion;
    } else numerator=product;
    if(is_small(numerator)) numerator=beam_small_to_big(signed_val(numerator),numerator_small);
    BeamBigDivision divided;
    if(!beam_big_div_rem(numerator,divisor,quotient,remainder,scratch,division_words,&divided)) {
        beam_release(domain,memory); p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE;
    }
    Eterm result=divided.quotient;
    if(beam_is_big(result)) result=publish_words(p,boxed_val(result),beam_big_size(result)+1);
    beam_release(domain,memory); return result;
bad_conversion:
    beam_release(domain,memory); return fail(p,BEAM_EXC_BADARG);
}

Eterm beam_bif_times_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return beam_mixed_times(p,args[0],args[1]); }
int beam_int_div_rem(BeamProcess *p,Eterm a,Eterm b,Eterm *quotient,Eterm *remainder)
{
    Eterm small_a[2],small_b[2]; p->last_native_cost=1;
    if(!(is_small(a)||beam_is_big(a)) || !(is_small(b)||beam_is_big(b)) || b==make_small(0)) {
        fail(p,BEAM_EXC_BADARITH); return 0;
    }
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { allocation_failure(p,BEAM_ALLOC_WORK_LIMIT); return 0; }
    if(is_small(a) && is_small(b)) {
        Sint q=signed_val(a)/signed_val(b),r=signed_val(a)%signed_val(b);
        Eterm result;
        if(IS_SSMALL(q)) result=make_small(q);
        else { beam_small_to_big(q,small_a); result=publish_words(p,small_a,2); }
        if(is_non_value(result)) return 0;
        *quotient=result; *remainder=make_small(r); return 1;
    }
    if(a==make_small(0)) { *quotient=*remainder=make_small(0); return 1; }
    if(is_small(a)) a=beam_small_to_big(signed_val(a),small_a);
    if(is_small(b)) b=beam_small_to_big(signed_val(b),small_b);
    size_t xl=beam_big_size(a),yl=beam_big_size(b),sum,scratch_words,total,bytes;
    if(xl>BEAM_BIG_ARITY_MAX || yl>BEAM_BIG_ARITY_MAX) { fail(p,BEAM_EXC_SYSTEM_LIMIT); return 0; }
    if(!beam_size_add(xl,yl,&sum) || !beam_size_add(sum,1,&scratch_words) ||
       !beam_size_mul(sum,2,&total) || !beam_size_add(total,3,&total) || !beam_size_mul(total,sizeof(Eterm),&bytes)) {
        allocation_failure(p,BEAM_ALLOC_LIMIT); return 0;
    }
    /* Normalized division bounds estimate corrections to two and add-back
     * to one per quotient digit. Prepay the full rectangular traversal plus
     * normalization/copies, including the single-digit and comparison paths. */
    uint64_t work=5*(uint64_t)(xl>=yl?xl-yl+1:0)*yl+8*(uint64_t)sum+8;
    if(!beam_work_domain_charge(domain,work)) { allocation_failure(p,BEAM_ALLOC_WORK_LIMIT); return 0; }
    p->last_native_cost+=beam_work_bulk_units(work);
    Eterm *memory; BeamAllocStatus status=beam_alloc_domain_allocate(domain,bytes,(void **)&memory);
    if(status!=BEAM_ALLOC_OK) { allocation_failure(p,status); return 0; }
    Eterm *q=memory,*r=q+xl+1,*scratch=r+yl+1;
    BeamBigDivision result;
    if(!beam_big_div_rem(a,b,q,r,scratch,scratch_words,&result)) {
        p->status=BEAM_PROCESS_INVALID; beam_release(domain,memory); return 0;
    }
    size_t qwords=beam_is_big(result.quotient)?beam_big_size(result.quotient)+1:0;
    size_t rwords=beam_is_big(result.remainder)?beam_big_size(result.remainder)+1:0;
    size_t need,collections=p->collections;
    if(!beam_size_add(qwords+rwords,p->heap_reserved,&need)) {
        allocation_failure(p,BEAM_ALLOC_LIMIT); beam_release(domain,memory); return 0;
    }
    /* Both results are published after a single reservation. Publishing one
     * before reserving the other would leave an unrooted moving C operand. */
    if((qwords || rwords) && !beam_heap_reserve(p,need,MAX_REG)) {
        allocation_failure(p,beam_alloc_domain_failure(domain)); beam_release(domain,memory); return 0;
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    if(qwords) { memcpy(p->htop,q,qwords*sizeof(Eterm)); result.quotient=make_boxed(p->htop); p->htop+=qwords; }
    if(rwords) { memcpy(p->htop,r,rwords*sizeof(Eterm)); result.remainder=make_boxed(p->htop); p->htop+=rwords; }
    beam_release(domain,memory); *quotient=result.quotient; *remainder=result.remainder; return 1;
}
Eterm beam_bif_intdiv_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm quotient,remainder; (void)pc;
    return beam_int_div_rem(p,args[0],args[1],&quotient,&remainder)?quotient:THE_NON_VALUE;
}
Eterm beam_bif_rem_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm quotient,remainder; (void)pc;
    return beam_int_div_rem(p,args[0],args[1],&quotient,&remainder)?remainder:THE_NON_VALUE;
}
Eterm beam_unary_minus(BeamProcess *p,Eterm value)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    if(is_small(value) || beam_is_big(value)) {
        /* Native unary negation is big_minus(zero,value), including the
         * asymmetric MIN_SMALL boundary. Compute before possible collection. */
        Eterm result=integer_arithmetic(p,make_small(0),value,1);
        if(is_non_value(result) && p->status==BEAM_PROCESS_NO_MEMORY && beam_alloc_domain_failure(domain)!=BEAM_ALLOC_OK)
            return allocation_failure(p,beam_alloc_domain_failure(domain));
        return result;
    }
    if(is_float_term(value)) {
        Uint bits=boxed_val(value)[1]; Eterm words[2];
        if((bits&UINT64_C(0x7ff0000000000000))==UINT64_C(0x7ff0000000000000)) return fail(p,BEAM_EXC_BADARITH);
        /* IEEE unary negation flips both signed zeros, without rounding or
         * floating-environment effects. Nonfinite results remain badarith. */
        words[0]=_make_header(1,FLOAT_SUBTAG); words[1]=bits^UINT64_C(0x8000000000000000);
        return publish_words(p,words,2);
    }
    return fail(p,BEAM_EXC_BADARITH);
}
Eterm beam_bif_plus_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=1;
    if(is_small(args[0]) || beam_is_big(args[0]) || is_float_term(args[0])) return args[0];
    return fail(p,BEAM_EXC_BADARITH);
}
Eterm beam_bif_minus_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return beam_unary_minus(p,args[0]); }
static Eterm mixed_minus(BeamProcess *p,Eterm a,Eterm b)
{
    p->last_native_cost=0;
    if((is_small(a)||beam_is_big(a)) && (is_small(b)||beam_is_big(b))) return integer_arithmetic(p,a,b,1);
    if(is_float_term(a) || is_float_term(b)) return float_arithmetic(p,a,b,FLOAT_SUBTRACT);
    return fail(p,BEAM_EXC_BADARITH);
}
Eterm beam_bif_minus_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; return mixed_minus(p,args[0],args[1]);
}
static Eterm shift_integer(BeamProcess *p,Eterm value,int left,size_t bits)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm local[2],*words; size_t input_words,capacity,bytes,work; void *memory=NULL;
    if(!bits || (is_small(value) && signed_val(value)==0)) return value;
    if(is_small(value) && !left) {
        if(bits>=SMALL_BITS-1) return make_small(signed_val(value)<0?-1:0);
        return make_small(signed_val(value)>>bits);
    }
    if(is_small(value) && left && bits<64) {
        __extension__ typedef __int128 BeamWide;
        BeamWide shifted=(BeamWide)signed_val(value)*((BeamWide)1<<bits);
        if(shifted>=MIN_SMALL && shifted<=MAX_SMALL) return make_small((Sint)shifted);
    }
    input_words=is_small(value)?1:beam_big_size(value);
    if(left) {
        size_t word_shift=bits/64;
        if(word_shift>BEAM_BIG_ARITY_MAX-input_words) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
        capacity=input_words+word_shift+3;
        if(capacity>BEAM_BIG_ARITY_MAX+3u) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    } else capacity=input_words+2;
    if(!beam_size_mul(capacity,sizeof(Eterm),&bytes)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    work=1+input_words+capacity+beam_work_bulk_units(bytes);
    if(!beam_work_domain_charge(domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=work;
    BeamAllocStatus status=beam_alloc_domain_allocate(domain,bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    words=memory;
    if(is_small(value)) value=beam_small_to_big(signed_val(value),local);
    Eterm shifted=beam_big_shift(value,left,bits,words,capacity);
    if(is_nil(shifted)) {
        if(beam_alloc_domain_release(domain,words)!=BEAM_ALLOC_OK) abort();
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    }
    Eterm result=is_small(shifted)?shifted:publish_words(p,words,beam_big_size(shifted)+1);
    if(beam_alloc_domain_release(domain,words)!=BEAM_ALLOC_OK) abort();
    return result;
}
Eterm beam_bif_bsr_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm value=args[0],shift=args[1]; Sint amount;
    (void)pc; p->last_native_cost=1;
    if(!(is_small(value)||beam_is_big(value)) || !(is_small(shift)||beam_is_big(shift))) return fail(p,BEAM_EXC_BADARITH);
    if(beam_is_big(shift)) {
        if(!big_is_negative(shift)) return make_small(is_small(value)?(signed_val(value)<0?-1:0):(big_is_negative(value)?-1:0));
        if(is_small(value) && signed_val(value)==0) return value;
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    }
    amount=signed_val(shift);
    if(amount>=0) {
        if(is_small(value)) {
            if((Uint)amount>=SMALL_BITS-1) return make_small(signed_val(value)<0?-1:0);
            return make_small(signed_val(value)>>amount);
        }
        return shift_integer(p,value,0,(size_t)amount);
    }
    return shift_integer(p,value,1,(size_t)-amount);
}
Eterm beam_bif_bsl_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm value=args[0],shift=args[1]; Sint amount;
    (void)pc; p->last_native_cost=1;
    if(!(is_small(value)||beam_is_big(value)) || !(is_small(shift)||beam_is_big(shift))) return fail(p,BEAM_EXC_BADARITH);
    if(beam_is_big(shift)) {
        if(big_is_negative(shift)) return make_small(is_small(value)?(signed_val(value)<0?-1:0):(big_is_negative(value)?-1:0));
        if(is_small(value) && signed_val(value)==0) return value;
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    }
    amount=signed_val(shift);
    return amount>=0?shift_integer(p,value,1,(size_t)amount):shift_integer(p,value,0,(size_t)-amount);
}
static unsigned char binary_view_byte(BeamBitstringView view,size_t index)
{
    size_t bit=view.bit_offset+index*8,byte=bit/8,shift=bit%8;
    if(!shift) return view.data[byte];
    return (unsigned char)((view.data[byte]<<shift)|(view.data[byte+1]>>(8-shift)));
}
static int radix_digit(unsigned char byte)
{
    if(byte>='0' && byte<='9') return byte-'0';
    if(byte>='a' && byte<='z') return byte-'a'+10;
    if(byte>='A' && byte<='Z') return byte-'A'+10;
    return -1;
}
static Eterm integer_from_radix_view(BeamProcess *p,BeamBitstringView view,unsigned radix)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    size_t bytes,start=0,digits=0,bit_count,word_count,allocation_bytes;
    int negative=0; Eterm *words,result; void *memory=NULL; BeamAllocStatus status;
    if((view.bit_size&7) || !view.bit_size) return fail(p,BEAM_EXC_BADARG);
    bytes=view.bit_size/8;
    if(!beam_work_domain_charge(domain,1+bytes+beam_work_bulk_units(bytes))) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=1+bytes+beam_work_bulk_units(bytes);
    unsigned char first=binary_view_byte(view,0);
    if(first=='-' || first=='+') { negative=first=='-'; start=1; }
    if(start==bytes) return fail(p,BEAM_EXC_BADARG);
    size_t first_significant=bytes;
    for(size_t i=start;i<bytes;++i) {
        int digit=radix_digit(binary_view_byte(view,i));
        if(digit<0 || (unsigned)digit>=radix) return fail(p,BEAM_EXC_BADARG);
        if(digit && first_significant==bytes) first_significant=i;
    }
    /* A zero-valued string succeeds even if its sign is negative. */
    if(first_significant==bytes) return make_small(0);
    start=first_significant; digits=bytes-start;
    if(radix==10) {
        /* 10^100000 < 2^332193: preserve the decimal bound and costs. */
        if(digits>(UINT64_MAX-99999u)/332193u) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
        bit_count=(digits*332193u+99999u)/100000u;
    } else {
        unsigned bits_per_digit=0;
        for(unsigned maximum=radix-1;maximum;maximum>>=1) ++bits_per_digit;
        if(!beam_size_mul(digits,bits_per_digit,&bit_count) || bit_count>SIZE_MAX-63) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    }
    word_count=(bit_count+63u)/64u;
    /* The general radix estimate may be loose. Cap scratch capacity, not the
     * value: only actual limb growth may reject a representable magnitude. */
    if(radix!=10 && word_count>BEAM_BIG_ARITY_MAX+1) word_count=BEAM_BIG_ARITY_MAX+1;
    if(!word_count) word_count=1;
    /* Capacity is an upper bound, not the normalized result's arity. Keep
     * one spare limb so valid values near the native ceiling are not denied
     * merely because their decimal digit count rounds the estimate upward. */
    if(word_count>BEAM_BIG_ARITY_MAX+1 || !beam_size_add(word_count,1,&allocation_bytes) ||
       !beam_size_mul(allocation_bytes,sizeof(Eterm),&allocation_bytes)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    words=NULL;
    status=beam_alloc_domain_allocate(domain,allocation_bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    words=memory; memset(words,0,allocation_bytes); size_t used=1;
    for(size_t i=0;i<digits;++i) {
        if(!beam_work_domain_charge(domain,used+1)) {
            if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
            p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
        }
        p->last_native_cost+=used+1;
        Uint carry=(Uint)radix_digit(binary_view_byte(view,start+i));
        for(size_t j=0;j<used;++j) {
            __uint128_t product=(__uint128_t)words[j+1]*radix+carry;
            words[j+1]=(Uint)product; carry=(Uint)(product>>64);
        }
        if(carry) {
            if(used==word_count) {
                if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
                return fail(p,BEAM_EXC_SYSTEM_LIMIT);
            }
            words[++used]=carry;
        }
    }
    if(used>BEAM_BIG_ARITY_MAX) result=fail(p,BEAM_EXC_SYSTEM_LIMIT);
    else if(used==1 && (words[1]<=(Uint)MAX_SMALL || (negative && words[1]<=(Uint)MAX_SMALL+1))) {
        Sint small=negative?-(Sint)words[1]:(Sint)words[1]; result=make_small(small);
    } else {
        words[0]=_make_header((Uint)used,negative?NEG_BIG_SUBTAG:POS_BIG_SUBTAG);
        result=publish_words(p,words,used+1);
    }
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
}
Eterm beam_bif_list_to_integer_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm tail=args[0]; size_t bytes=0; unsigned char *text; void *memory=NULL;
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    ++p->last_native_cost;
    if(!is_small(args[1]) || signed_val(args[1])<2 || signed_val(args[1])>36)
        return fail(p,BEAM_EXC_BADARG);
    unsigned radix=(unsigned)signed_val(args[1]);
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        ++p->last_native_cost;
        Eterm head=CAR(list_val(tail));
        if(!is_small(head) || signed_val(head)<0 || signed_val(head)>127 || bytes==BEAM_MAX_BINARY_BYTES)
            return fail(p,BEAM_EXC_BADARG);
        ++bytes; tail=CDR(list_val(tail));
    }
    if(!is_nil(tail) || !bytes) return fail(p,BEAM_EXC_BADARG);
    if(!beam_work_domain_charge(domain,bytes)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=bytes;
    BeamAllocStatus status=beam_alloc_domain_allocate(domain,bytes,(void **)&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    text=memory; tail=args[0];
    for(size_t i=0;i<bytes;++i) { text[i]=(unsigned char)signed_val(CAR(list_val(tail))); tail=CDR(list_val(tail)); }
    Eterm result=integer_from_radix_view(p,(BeamBitstringView){text,0,bytes*8},radix);
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
}
Eterm beam_bif_binary_to_integer_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamBitstringView view; (void)pc; p->last_native_cost=0;
    if(!beam_bitstring_view(args[0],&view)) return fail(p,BEAM_EXC_BADARG);
    return integer_from_radix_view(p,view,10);
}
Eterm beam_bif_binary_to_integer_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=1;
    if(!is_small(args[1]) || signed_val(args[1])<2 || signed_val(args[1])>36) return fail(p,BEAM_EXC_BADARG);
    BeamBitstringView view;
    if(!beam_bitstring_view(args[0],&view)) return fail(p,BEAM_EXC_BADARG);
    return integer_from_radix_view(p,view,(unsigned)signed_val(args[1]));
}
Eterm beam_bif_list_to_integer_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm tail=args[0]; size_t count=0,significant=0; Uint magnitude=0;
    int negative=0,wide_character=0,any_digit=0; (void)pc; p->last_native_cost=0;
    _Static_assert(MAX_SMALL>=INT64_C(99999999999999999) && MAX_SMALL<INT64_C(999999999999999999),"native decimal fast-path bound");
    if(!is_list(tail)) return fail(p,BEAM_EXC_BADARG);
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        ++p->last_native_cost;
        Eterm head=list_val(tail)[0];
        if(!is_small(head)) return fail(p,BEAM_EXC_BADARG);
        Sint character=signed_val(head); unsigned char byte=(unsigned char)(Uint)character;
        wide_character|=character<0 || character>255;
        if(!count && (character=='-' || character=='+')) negative=character=='-';
        else {
            if(byte<'0' || byte>'9') return fail(p,BEAM_EXC_BADARG);
            any_digit=1;
            if(byte!='0' || significant) {
                if(significant<18) ++significant;
                if(significant<=17) magnitude=magnitude*10+(byte-'0');
            }
        }
        if(count==SIZE_MAX/8) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
        ++count; tail=list_val(tail)[1];
    }
    if(!is_nil(tail) || !any_digit) return fail(p,BEAM_EXC_BADARG);
    /* OTP's base-10 fast path casts each small head to byte and accepts at
     * most 17 significant digits. Its big fallback instead converts the
     * original whole list to binary, rejecting out-of-byte-range heads. */
    if(significant<=17) return make_small(negative?-(Sint)magnitude:(Sint)magnitude);
    if(wide_character) return fail(p,BEAM_EXC_BADARG);
    if(!beam_work_domain_charge(domain,count)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=count;
    unsigned char *bytes; BeamAllocStatus status=beam_alloc_domain_allocate(domain,count,(void **)&bytes);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    /* The list is immutable and the domain allocation cannot collect. The
     * parser's borrowed view then points at independent, accounted storage
     * through its final possible collection; no fabricated binary term. */
    tail=args[0];
    for(size_t i=0;i<count;++i) { bytes[i]=(unsigned char)signed_val(list_val(tail)[0]); tail=list_val(tail)[1]; }
    Eterm result=integer_from_radix_view(p,(BeamBitstringView){bytes,0,count*8},10);
    beam_release(domain,bytes); return result;
}
static Eterm binary_float_view(BeamProcess *p,BeamBitstringView view)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    size_t bytes,buffer_size,work; char *buffer,*end;
    void *memory=NULL; BeamAllocStatus status; fenv_t previous; BeamNumericLocaleScope previous_locale;
    double value; int parse_errno;
    Eterm words[2];
    if((view.bit_size&7) || !view.bit_size) return fail(p,BEAM_EXC_BADARG);
    bytes=view.bit_size/8;
    if(bytes==SIZE_MAX || !beam_size_mul(bytes,2,&work) || !beam_size_add(work,1+beam_work_bulk_units(bytes),&work))
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=work; buffer_size=bytes+1;
    status=beam_alloc_domain_allocate(domain,buffer_size,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    buffer=memory;
    for(size_t i=0;i<bytes;++i) {
        unsigned char c=binary_view_byte(view,i);
        buffer[i]=(char)(c==','?'.':c);
    }
    buffer[bytes]='\0';
    size_t i=0;
    if(buffer[i]=='+' || buffer[i]=='-') ++i;
    size_t leading=i;
    while(i<bytes && buffer[i]>='0' && buffer[i]<='9') ++i;
    if(i==leading || i==bytes || buffer[i]!='.') goto badarg;
    ++i; size_t fraction=i;
    while(i<bytes && buffer[i]>='0' && buffer[i]<='9') ++i;
    if(i==fraction) goto badarg;
    if(i<bytes && (buffer[i]=='e' || buffer[i]=='E')) {
        ++i;
        if(i<bytes && (buffer[i]=='+' || buffer[i]=='-')) ++i;
        size_t exponent=i;
        while(i<bytes && buffer[i]>='0' && buffer[i]<='9') ++i;
        if(i==exponent) goto badarg;
    }
    if(i!=bytes) goto badarg;
    if(!p->entry_module->space->engine->numeric_locale.locale || fegetenv(&previous)) goto infrastructure_error;
    if(fesetenv(FE_DFL_ENV)) { (void)fesetenv(&previous); goto infrastructure_error; }
    if(beam_numeric_locale_enter(&p->entry_module->space->engine->numeric_locale,&previous_locale)) { (void)fesetenv(&previous); goto infrastructure_error; }
    errno=0; value=strtod(buffer,&end); parse_errno=errno;
    if(beam_numeric_locale_leave(&previous_locale)) { (void)fesetenv(&previous); goto infrastructure_error; }
    if(fesetenv(&previous)) goto infrastructure_error;
    if(end!=buffer+bytes || !isfinite(value) ||
       (parse_errno==ERANGE && (value==HUGE_VAL || value==-HUGE_VAL))) goto badarg;
    words[0]=_make_header(1,FLOAT_SUBTAG); memcpy(words+1,&value,sizeof(value));
    Eterm result=publish_words(p,words,2);
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
badarg:
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return fail(p,BEAM_EXC_BADARG);
infrastructure_error:
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    p->status=BEAM_PROCESS_EXCEPTION; return fail(p,BEAM_EXC_NOTSUP);
}
Eterm beam_bif_binary_to_float_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamBitstringView view; (void)pc; p->last_native_cost=0;
    if(!beam_bitstring_view(args[0],&view)) return fail(p,BEAM_EXC_BADARG);
    return binary_float_view(p,view);
}
Eterm beam_bif_list_to_float_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm tail=args[0]; size_t bytes=0; unsigned char *text; void *memory=NULL;
    (void)pc; p->last_native_cost=0;
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        ++p->last_native_cost;
        Eterm head=CAR(list_val(tail));
        if(!is_small(head) || signed_val(head)<0 || signed_val(head)>127 || bytes==BEAM_MAX_BINARY_BYTES)
            return fail(p,BEAM_EXC_BADARG);
        ++bytes; tail=CDR(list_val(tail));
    }
    if(!is_nil(tail) || !bytes) return fail(p,BEAM_EXC_BADARG);
    if(!beam_work_domain_charge(domain,bytes)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=bytes;
    BeamAllocStatus status=beam_alloc_domain_allocate(domain,bytes,(void **)&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    text=memory; tail=args[0];
    for(size_t i=0;i<bytes;++i) { text[i]=(unsigned char)signed_val(CAR(list_val(tail))); tail=CDR(list_val(tail)); }
    Eterm result=binary_float_view(p,(BeamBitstringView){text,0,bytes*8});
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
}
static Eterm binary_to_atom(BeamProcess *p,Eterm *args,int existing)
{
    BeamBitstringView view; BeamAtomTable *atoms=p->entry_module->space->atoms;
    unsigned char encoded[4*255]; size_t bytes,out_size=0; int latin1;
    Eterm atom=THE_NON_VALUE; BeamAtomStatus status;
    if(!beam_bitstring_view(args[0],&view) || (view.bit_size&7)) return fail(p,BEAM_EXC_BADARG);
    if(args[1]!=am_utf8 && args[1]!=am_unicode && args[1]!=am_latin1) return fail(p,BEAM_EXC_BADARG);
    latin1=args[1]==am_latin1; bytes=view.bit_size/8;
    if(bytes>(latin1?255u:4u*255u)) return fail(p,BEAM_EXC_BADARG);
    uint64_t work=1+(uint64_t)bytes*(latin1?2u:1u)+beam_work_bulk_units(bytes);
    if(!beam_work_domain_charge(p->entry_module->space->domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=work;
    for(size_t i=0;i<bytes;++i) {
        unsigned char c=binary_view_byte(view,i);
        if(!latin1 || c<0x80) encoded[out_size++]=c;
        else { encoded[out_size++]=(unsigned char)(0xc0|(c>>6)); encoded[out_size++]=(unsigned char)(0x80|(c&0x3f)); }
    }
    if(existing) status=beam_atoms_find(atoms,encoded,out_size,&atom);
    else status=beam_atoms_intern(atoms,encoded,out_size,&atom);
    if(status==BEAM_ATOM_OK) return atom;
    if(status==BEAM_ATOM_LIMIT) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(status==BEAM_ATOM_NO_MEMORY) return allocation_failure(p,BEAM_ALLOC_NO_MEMORY);
    return fail(p,BEAM_EXC_BADARG);
}
/* bif.c:list_to_atom_1/list_to_existing_atom_1 and
 * utils.c:erts_unicode_list_to_buf. At character 256 the length error wins
 * over an invalid head, but an improper tail is still badarg. */
static Eterm list_to_atom(BeamProcess *p,Eterm list,int existing)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    BeamAtomTable *atoms=p->entry_module->space->atoms;
    unsigned char bytes[4*255]; size_t size=0,count=0;
    p->last_native_cost=1;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    while(!is_nil(list)) {
        if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        ++p->last_native_cost;
        if(!is_list(list)) return fail(p,BEAM_EXC_BADARG);
        if(count==255) return fail(p,existing?BEAM_EXC_BADARG:BEAM_EXC_SYSTEM_LIMIT);
        Eterm value=CAR(list_val(list));
        if(!is_small(value)) return fail(p,BEAM_EXC_BADARG);
        Uint c=(Uint)signed_val(value);
        if(c>0x10ffff || (c>=0xd800 && c<=0xdfff)) return fail(p,BEAM_EXC_BADARG);
        size_t width=c<0x80?1:c<0x800?2:c<0x10000?3:4;
        if(!beam_work_domain_charge(domain,width)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        p->last_native_cost+=width;
        if(width==1) bytes[size++]=(unsigned char)c;
        else {
            if(width==2) bytes[size++]=(unsigned char)(0xc0|(c>>6));
            else if(width==3) bytes[size++]=(unsigned char)(0xe0|(c>>12));
            else bytes[size++]=(unsigned char)(0xf0|(c>>18));
            for(size_t shift=6*(width-1);shift;shift-=6)
                bytes[size++]=(unsigned char)(0x80|((c>>(shift-6))&63));
        }
        ++count; list=CDR(list_val(list));
    }
    /* Conservative bound for colliding-name comparisons, and (for insertion)
     * a second lookup plus transactional index/bucket rebuilding. Charge the
     * entire bound before entering atom publication; scratch never moves. */
    size_t entries,work;
    if(!beam_size_add(beam_atoms_count(atoms),1,&entries) ||
       !beam_size_mul(entries,(existing?1u:2u)*(size+8),&work))
        return allocation_failure(p,BEAM_ALLOC_LIMIT);
    if(!beam_work_domain_charge(domain,work)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=work;
    Eterm atom; BeamAtomStatus status=beam_atoms_find(atoms,bytes,size,&atom);
    if(status==BEAM_ATOM_NOT_FOUND && !existing) status=beam_atoms_intern(atoms,bytes,size,&atom);
    if(status==BEAM_ATOM_OK) return atom;
    if(status==BEAM_ATOM_NO_MEMORY) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return allocation_failure(p,cause==BEAM_ALLOC_OK?BEAM_ALLOC_NO_MEMORY:cause);
    }
    if(status==BEAM_ATOM_NOT_FOUND) return fail(p,BEAM_EXC_BADARG);
    if(status==BEAM_ATOM_LIMIT) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    /* Parsed scalar UTF-8 and serialized publication cannot be invalid/busy. */
    p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE;
}
Eterm beam_bif_list_to_atom_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return list_to_atom(p,args[0],0); }
Eterm beam_bif_list_to_existing_atom_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return list_to_atom(p,args[0],1); }

/* Only committed namespace names reach this decoder: atom admission already
 * proves canonical scalar UTF-8 and at most 255 characters, including NUL.
 * Namespace-owned name storage is immutable and outside the moving heap. */
static Uint atom_name_scalar(BeamBeamBytes name,size_t *position)
{
    assert(*position<name.size);
    unsigned first=name.data[(*position)++],following; Uint code;
    if(first<0x80) return first;
    assert(first>=0xc2 && first<=0xf4);
    if(first<0xe0) { following=1; code=first&0x1f; }
    else if(first<0xf0) { following=2; code=first&0x0f; }
    else { following=3; code=first&0x07; }
    assert(following<=name.size-*position);
    while(following--) code=(code<<6)|(name.data[(*position)++]&0x3f);
    return code;
}
Eterm beam_bif_atom_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; BeamBeamBytes name;
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=1;
    if(!is_atom(args[0]) || beam_atoms_name(p->entry_module->space->atoms,args[0],&name)!=BEAM_ATOM_OK)
        return fail(p,BEAM_EXC_BADARG);
    if(!name.size) return NIL;
    /* Bound two decoding passes and cons construction by encoded byte count.
     * No guest heap pointer or dynamically allocated scratch crosses GC. */
    uint64_t work=3*(uint64_t)name.size+beam_work_bulk_units(2*name.size);
    if(!beam_work_domain_charge(domain,work)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=work;
    size_t position=0,count=0;
    while(position<name.size) { (void)atom_name_scalar(name,&position); ++count; }
    size_t words,need,collections=p->collections;
    if(!beam_size_mul(count,2,&words) || !beam_size_add(words,p->heap_reserved,&need)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm *first=p->htop,*cell=first; position=0;
    for(size_t i=0;i<count;++i,cell+=2) {
        cell[0]=make_small((Sint)atom_name_scalar(name,&position));
        cell[1]=i+1<count?make_list(cell+2):NIL;
    }
    p->htop=cell; return make_list(first);
}
static Eterm atom_to_binary(BeamProcess *p,Eterm atom,Eterm encoding)
{
    BeamAtomTable *atoms=p->entry_module->space->atoms; BeamBeamBytes name;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    unsigned char latin1[4*255]; const unsigned char *data; size_t size,bits,words,need,work;
    BeamAtomStatus atom_status; BeamAllocStatus alloc_status; Eterm result;
    if(!is_atom(atom) || (encoding!=am_utf8 && encoding!=am_unicode && encoding!=am_latin1))
        return fail(p,BEAM_EXC_BADARG);
    atom_status=beam_atoms_name(atoms,atom,&name);
    if(atom_status!=BEAM_ATOM_OK) return fail(p,BEAM_EXC_BADARG);
    if(!beam_size_mul(name.size,encoding==am_latin1?2:1,&work) ||
       !beam_size_add(work,1+beam_work_bulk_units(name.size),&work)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=work;
    data=name.data; size=name.size;
    if(encoding==am_latin1) {
        size_t pos=0,out=0;
        while(pos<name.size) {
            Uint code=atom_name_scalar(name,&pos);
            if(code>255) return fail(p,BEAM_EXC_BADARG);
            latin1[out++]=(unsigned char)code;
        }
        data=latin1; size=out;
    }
    if(!beam_size_mul(size,8,&bits) || !(words=beam_bitstring_heap_words(bits)) ||
       !beam_size_add(words,p->heap_reserved,&need)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    alloc_status=beam_bitstring_build(domain,&p->off_heap,&p->htop,data,bits,0,&result);
    if(alloc_status!=BEAM_ALLOC_OK) return allocation_failure(p,alloc_status);
    return result;
}
Eterm beam_bif_atom_to_binary_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return atom_to_binary(p,args[0],am_utf8); }
Eterm beam_bif_atom_to_binary_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return atom_to_binary(p,args[0],args[1]); }
static int float_short_text(double value,char *output,size_t capacity)
{
    char raw[64],digits[32],fixed[512],scientific[64]; int raw_size=-1,sign=0,exponent=0;
    for(int precision=1;precision<=17;++precision) {
        int size=snprintf(raw,sizeof(raw),"%.*g",precision,value);
        if(size<0 || (size_t)size>=sizeof(raw)) return -1;
        char *end; double parsed=strtod(raw,&end);
        if(end==raw+size && memcmp(&parsed,&value,sizeof(value))==0) { raw_size=size; break; }
    }
    if(raw_size<0) return -1;
    size_t pos=0;
    if(raw[pos]=='-' || raw[pos]=='+') { sign=raw[pos]=='-'; ++pos; }
    size_t digit_count=0,decimal_position=0; int saw_point=0;
    for(;pos<(size_t)raw_size && raw[pos]!='e' && raw[pos]!='E';++pos) {
        if(raw[pos]=='.') { saw_point=1; decimal_position=digit_count; continue; }
        if(raw[pos]<'0' || raw[pos]>'9' || digit_count==sizeof(digits)) return -1;
        digits[digit_count++]=raw[pos];
    }
    if(!saw_point) decimal_position=digit_count;
    if(pos<(size_t)raw_size) {
        ++pos; int exponent_sign=1;
        if(raw[pos]=='-' || raw[pos]=='+') { if(raw[pos++]=='-') exponent_sign=-1; }
        if(pos==(size_t)raw_size) return -1;
        for(;pos<(size_t)raw_size;++pos) {
            if(raw[pos]<'0' || raw[pos]>'9') return -1;
            exponent=exponent*10+(raw[pos]-'0');
        }
        exponent*=exponent_sign;
    }
    if(!digit_count) return -1;
    int point=(int)decimal_position+exponent;
    size_t f=0;
    if(sign) fixed[f++]='-';
    if(point<=0) {
        fixed[f++]='0'; fixed[f++]='.';
        for(int i=0;i< -point;++i) fixed[f++]='0';
        for(size_t i=0;i<digit_count;++i) fixed[f++]=digits[i];
    } else if((size_t)point>=digit_count) {
        for(size_t i=0;i<digit_count;++i) fixed[f++]=digits[i];
        for(size_t i=digit_count;i<(size_t)point;++i) fixed[f++]='0';
        fixed[f++]='.'; fixed[f++]='0';
    } else {
        for(int i=0;i<point;++i) fixed[f++]=digits[i];
        fixed[f++]='.';
        for(size_t i=(size_t)point;i<digit_count;++i) fixed[f++]=digits[i];
    }
    size_t s=0;
    if(sign) scientific[s++]='-';
    scientific[s++]=digits[0]; scientific[s++]='.';
    if(digit_count==1) scientific[s++]='0';
    else for(size_t i=1;i<digit_count;++i) scientific[s++]=digits[i];
    scientific[s++]='e';
    int scientific_exponent=point-1;
    if(scientific_exponent<0) { scientific[s++]='-'; scientific_exponent=-scientific_exponent; }
    char exponent_digits[8]; size_t exponent_count=0;
    do { exponent_digits[exponent_count++]=(char)('0'+scientific_exponent%10); scientific_exponent/=10; }
    while(scientific_exponent);
    while(exponent_count) scientific[s++]=exponent_digits[--exponent_count];
    const char *selected; size_t selected_size;
    if(s<f) { selected=scientific; selected_size=s; }
    else { selected=fixed; selected_size=f; }
    if(selected_size>=capacity) return -1;
    memcpy(output,selected,selected_size); output[selected_size]='\0'; return (int)selected_size;
}
Eterm beam_bif_float_to_binary_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    char output[256]; size_t options=0,output_size,bits,words,need;
    Eterm opts=args[1]; int mode=0,compact=0,decimals=20; double value; fenv_t previous;
    BeamNumericLocaleScope locale_saved; (void)pc; p->last_native_cost=0;
    if(!is_float_term(args[0])) return fail(p,BEAM_EXC_BADARG);
    memcpy(&value,boxed_val(args[0])+1,sizeof(value));
    while(is_list(opts)) {
        Eterm option=CAR(list_val(opts));
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++options; ++p->last_native_cost;
        if(option==am_compact) compact=1;
        else if(option==am_short) mode=1;
        else if(is_tuple(option)) {
            Eterm *tuple=tuple_val(option);
            if(arityval(tuple[0])!=2 || !is_small(tuple[2])) return fail(p,BEAM_EXC_BADARG);
            Sint number=signed_val(tuple[2]);
            if(number<INT_MIN || number>255) return fail(p,BEAM_EXC_BADARG);
            if(tuple[1]==am_decimals) { mode=2; decimals=(int)number; }
            else if(tuple[1]==am_scientific) { mode=3; decimals=(int)number; }
            else return fail(p,BEAM_EXC_BADARG);
        } else return fail(p,BEAM_EXC_BADARG);
        opts=CDR(list_val(opts));
    }
    if(!is_nil(opts)) return fail(p,BEAM_EXC_BADARG);
    if(mode==2 && decimals<0) return fail(p,BEAM_EXC_BADARG);
    if(!beam_work_domain_charge(domain,1+options+((mode==1)?17*256:256))) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=1+options+((mode==1)?17*256:256);
    if(fegetenv(&previous)) goto float_infrastructure_error;
    if(fesetenv(FE_DFL_ENV)) { (void)fesetenv(&previous); goto float_infrastructure_error; }
    if(beam_numeric_locale_enter(&p->entry_module->space->engine->numeric_locale,&locale_saved)) { (void)fesetenv(&previous); goto float_infrastructure_error; }
    if(mode==1) { int length=float_short_text(value,output,sizeof(output)); output_size=length>0?(size_t)length:0; }
    else {
        int n;
        if(mode==2) n=snprintf(output,sizeof(output),"%.*f",decimals,value);
        else if(mode==3 || mode==0) {
            if(decimals<0) n=snprintf(output,sizeof(output),"%e",value);
            else n=snprintf(output,sizeof(output),"%.*e",decimals,value);
        } else n=-1;
        if(n<0 || (size_t)n>=sizeof(output)) output_size=0;
        else {
            output_size=(size_t)n;
            if(mode==2 && compact && decimals>0) {
                while(output_size && output[output_size-1]=='0') --output_size;
                if(output_size && output[output_size-1]=='.') --output_size;
                output[output_size]='\0';
            }
        }
    }
    if(beam_numeric_locale_leave(&locale_saved)) { (void)fesetenv(&previous); goto float_infrastructure_error; }
    if(fesetenv(&previous)) goto float_infrastructure_error;
    if(!output_size) return fail(p,BEAM_EXC_BADARG);
    if(!beam_size_mul(output_size,8,&bits) || !(words=beam_bitstring_heap_words(bits)) ||
       !beam_size_add(words,p->heap_reserved,&need)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm result; BeamAllocStatus status=beam_bitstring_build(domain,&p->off_heap,&p->htop,(const unsigned char *)output,bits,0,&result);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    return result;
float_infrastructure_error:
    p->status=BEAM_PROCESS_EXCEPTION; return fail(p,BEAM_EXC_NOTSUP);
}
static Eterm float_to_list(BeamProcess *p,Eterm number,Eterm opts)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    char output[512]; size_t option_count=0,output_size,heap_words,need,work;
    int mode=0,compact=0,decimals=20; double value; fenv_t previous;
    BeamNumericLocaleScope locale_saved; p->last_native_cost=0;
    if(!is_float_term(number)) return fail(p,BEAM_EXC_BADARG);
    memcpy(&value,boxed_val(number)+1,sizeof(value));
    while(is_list(opts)) {
        Eterm option=CAR(list_val(opts));
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++option_count; ++p->last_native_cost;
        if(option==am_compact) compact=1;
        else if(option==am_short) mode=1;
        else if(is_tuple(option)) {
            Eterm *tuple=tuple_val(option);
            if(arityval(tuple[0])!=2 || !is_small(tuple[2])) return fail(p,BEAM_EXC_BADARG);
            Sint precision=signed_val(tuple[2]);
            if(precision<INT_MIN || precision>255) return fail(p,BEAM_EXC_BADARG);
            if(tuple[1]==am_decimals) { mode=2; decimals=(int)precision; }
            else if(tuple[1]==am_scientific) { mode=3; decimals=(int)precision; }
            else return fail(p,BEAM_EXC_BADARG);
        } else return fail(p,BEAM_EXC_BADARG);
        opts=CDR(list_val(opts));
    }
    if(!is_nil(opts) || (mode==2 && decimals<0)) return fail(p,BEAM_EXC_BADARG);
    if(!beam_work_domain_charge(domain,1+option_count+512)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=1+option_count+512;
    if(fegetenv(&previous)) goto float_list_environment_error;
    if(fesetenv(FE_DFL_ENV)) { (void)fesetenv(&previous); goto float_list_environment_error; }
    if(beam_numeric_locale_enter(&p->entry_module->space->engine->numeric_locale,&locale_saved)) { (void)fesetenv(&previous); goto float_list_environment_error; }
    if(mode==1) {
        int length=float_short_text(value,output,sizeof(output)); output_size=length>0?(size_t)length:0;
    } else {
        int length=mode==2?snprintf(output,sizeof(output),"%.*f",decimals,value):
            mode==3? (decimals<0?snprintf(output,sizeof(output),"%e",value):snprintf(output,sizeof(output),"%.*e",decimals,value)):
                    snprintf(output,sizeof(output),"%.*e",20,value);
        output_size=length>0 && (size_t)length<sizeof(output)?(size_t)length:0;
        if(mode==2 && compact && decimals>0) {
            while(output_size && output[output_size-1]=='0') --output_size;
            if(output_size && output[output_size-1]=='.') --output_size;
            output[output_size]='\0';
        }
    }
    if(beam_numeric_locale_leave(&locale_saved)) { (void)fesetenv(&previous); goto float_list_environment_error; }
    if(fesetenv(&previous)) goto float_list_environment_error;
    if(!output_size) return fail(p,BEAM_EXC_BADARG);
    if(!beam_size_mul(output_size,2,&heap_words) || !beam_size_add(heap_words,p->heap_reserved,&need) ||
       !beam_size_mul(output_size,2,&work)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,(Uint)work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=work;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm result=NIL;
    for(size_t i=output_size;i;--i) {
        Eterm *cell=p->htop; cell[0]=make_small((unsigned char)output[i-1]); cell[1]=result;
        result=make_list(cell); p->htop+=2;
    }
    return result;
float_list_environment_error:
    p->status=BEAM_PROCESS_EXCEPTION; return fail(p,BEAM_EXC_NOTSUP);
}
Eterm beam_bif_float_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; Eterm options=NIL; return float_to_list(p,args[0],options);
}
Eterm beam_bif_float_to_list_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return float_to_list(p,args[0],args[1]); }
typedef enum { INTEGER_TEXT_BINARY, INTEGER_TEXT_LIST } IntegerTextKind;
static Eterm integer_text(BeamProcess *p,Eterm value,Eterm radix,IntegerTextKind kind)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm small[2],*digits; Uint base; size_t count,digit_bytes,output_capacity,total_bytes;
    unsigned char *output; void *memory=NULL; BeamAllocStatus status; int negative; size_t output_digits=0;
    p->last_native_cost=0;
    if(!(is_small(value)||beam_is_big(value)) || !is_small(radix)) return fail(p,BEAM_EXC_BADARG);
    Sint signed_base=signed_val(radix);
    if(signed_base<2 || signed_base>36) return fail(p,BEAM_EXC_BADARG);
    base=(Uint)signed_base; negative=is_small(value)?signed_val(value)<0:big_is_negative(value);
    if(is_small(value)) value=beam_small_to_big(signed_val(value),small);
    count=beam_big_size(value);
    if(!beam_size_mul(count,sizeof(Eterm),&digit_bytes) || !beam_size_mul(count,64,&output_capacity) ||
       !beam_size_add(output_capacity,2,&output_capacity) || !beam_size_add(digit_bytes,output_capacity,&total_bytes))
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,1+count)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1+count;
    status=beam_alloc_domain_allocate(domain,total_bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    digits=memory; output=(unsigned char *)memory+digit_bytes;
    for(size_t i=0;i<count;++i) digits[i]=boxed_val(value)[i+1];
    if(count==1 && digits[0]==0) output[output_digits++]='0';
    else {
        for(;;) {
            if(!beam_work_domain_charge(domain,count)) { status=BEAM_ALLOC_WORK_LIMIT; goto work_failed; }
            p->last_native_cost+=count;
            Uint remainder=0;
            for(size_t i=count;i;--i) {
                __uint128_t dividend=((__uint128_t)remainder<<64)|digits[i-1];
                digits[i-1]=(Uint)(dividend/base); remainder=(Uint)(dividend%base);
            }
            if(output_digits>=output_capacity) { status=BEAM_ALLOC_LIMIT; goto allocation_failed; }
            output[output_digits++]=(unsigned char)(remainder<10?'0'+remainder:'A'+remainder-10);
            while(count>1 && digits[count-1]==0) --count;
            if(count==1 && digits[0]==0) break;
        }
    }
    if(!beam_work_domain_charge(domain,output_digits+(negative?output_digits:0))) { status=BEAM_ALLOC_WORK_LIMIT; goto work_failed; }
    p->last_native_cost+=output_digits+(negative?output_digits:0);
    for(size_t i=0;i<output_digits/2;++i) {
        unsigned char c=output[i]; output[i]=output[output_digits-i-1]; output[output_digits-i-1]=c;
    }
    size_t result_size=output_digits;
    if(negative) { memmove(output+1,output,output_digits); output[0]='-'; ++result_size; }
    size_t bits=0,heap_words,need,collections=p->collections;
    switch(kind) {
    case INTEGER_TEXT_BINARY:
        if(!beam_size_mul(result_size,8,&bits) || !(heap_words=beam_bitstring_heap_words(bits))) { status=BEAM_ALLOC_LIMIT; goto allocation_failed; }
        break;
    case INTEGER_TEXT_LIST:
        if(!beam_size_mul(result_size,2,&heap_words)) { status=BEAM_ALLOC_LIMIT; goto allocation_failed; }
        if(!beam_work_domain_charge(domain,result_size)) { status=BEAM_ALLOC_WORK_LIMIT; goto work_failed; }
        p->last_native_cost+=result_size;
        break;
    default: abort();
    }
    if(!beam_size_add(heap_words,p->heap_reserved,&need)) { status=BEAM_ALLOC_LIMIT; goto allocation_failed; }
    /* Only independent scratch bytes survive this collection; no borrowed
     * integer limbs or caller argument aliases are read afterward. */
    if(!beam_heap_reserve(p,need,MAX_REG)) { status=beam_alloc_domain_failure(domain); goto allocation_failed; }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm result=NIL;
    if(kind==INTEGER_TEXT_LIST) {
        for(size_t i=result_size;i>0;--i) { result=CONS(p->htop,make_small(output[i-1]),result); p->htop+=2; }
    } else {
        status=beam_bitstring_build(domain,&p->off_heap,&p->htop,output,bits,0,&result);
        if(status!=BEAM_ALLOC_OK) goto allocation_failed;
    }
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
work_failed:
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
allocation_failed:
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return allocation_failure(p,status);
}
Eterm beam_bif_integer_to_binary_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return integer_text(p,args[0],args[1],INTEGER_TEXT_BINARY); }
Eterm beam_bif_integer_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return integer_text(p,args[0],make_small(10),INTEGER_TEXT_LIST); }
Eterm beam_bif_integer_to_list_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return integer_text(p,args[0],args[1],INTEGER_TEXT_LIST); }
Eterm beam_bif_binary_to_atom_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ Eterm encoded[2]={args[0],am_utf8}; (void)pc; p->last_native_cost=0; return binary_to_atom(p,encoded,0); }
Eterm beam_bif_binary_to_existing_atom_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ Eterm encoded[2]={args[0],am_utf8}; (void)pc; p->last_native_cost=0; return binary_to_atom(p,encoded,1); }
Eterm beam_bif_binary_to_atom_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return binary_to_atom(p,args,0); }
Eterm beam_bif_binary_to_existing_atom_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return binary_to_atom(p,args,1); }
static Eterm exact_equal(BeamProcess *p,Eterm left,Eterm right,int negate)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; int equal=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    BeamAllocStatus status=beam_term_equal(domain,left,right,&equal);
    if(status!=BEAM_ALLOC_OK) {
        BeamAllocStatus failure=beam_alloc_domain_failure(domain);
        if(failure==BEAM_ALLOC_OK) failure=status;
        return allocation_failure(p,failure);
    }
    return (equal!=negate)?am_true:am_false;
}
Eterm beam_bif_seq_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return exact_equal(p,args[0],args[1],0); }
Eterm beam_bif_sneq_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return exact_equal(p,args[0],args[1],1); }
static int proper_list_count(BeamProcess *,Eterm,size_t *);
static int compare_integer_terms(BeamProcess *p,Eterm left,Eterm right,int *order)
{
    Eterm left_words[2],right_words[2];
    if(is_small(left)) left=beam_small_to_big(signed_val(left),left_words);
    if(is_small(right)) right=beam_small_to_big(signed_val(right),right_words);
    int left_negative=big_is_negative(left),right_negative=big_is_negative(right);
    if(left_negative!=right_negative) { *order=left_negative?-1:1; return 1; }
    size_t left_size=beam_big_size(left),right_size=beam_big_size(right);
    if(left_size!=right_size) {
        *order=(left_size<right_size?-1:1)*(left_negative?-1:1); return 1;
    }
    if(!beam_work_domain_charge(p->entry_module->space->domain,left_size)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return 0;
    }
    p->last_native_cost+=left_size;
    const Eterm *a=boxed_val(left),*b=boxed_val(right);
    while(left_size) {
        --left_size;
        if(a[left_size+1]!=b[left_size+1]) {
            *order=(a[left_size+1]<b[left_size+1]?-1:1)*(left_negative?-1:1); return 1;
        }
    }
    *order=0; return 1;
}
static int integer_exact_double(BeamProcess *p,Eterm value,double *output)
{
    if(is_small(value)) {
        Sint integer=signed_val(value); double number=(double)integer;
        if((Sint)number!=integer) return 0;
        *output=number; return 1;
    }
    size_t words=beam_big_size(value); const Eterm *digits=boxed_val(value);
    if(!beam_work_domain_charge(p->entry_module->space->domain,words)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return -1;
    }
    p->last_native_cost+=words;
    Uint top=digits[words]; size_t high=0;
    while(top) { ++high; top>>=1; }
    size_t bits=(words-1)*64+high;
    if(bits>1024) return 2;
    if(bits<=53) return 0; /* noncanonical large integer, fail closed */
    size_t discarded=bits-53,whole=discarded/64,rest=discarded%64;
    for(size_t i=0;i<whole;++i) if(digits[i+1]) return 0;
    if(rest && (digits[whole+1]&(((Uint)1<<rest)-1))) return 0;
    return beam_big_to_double(value,output)==0?1:0;
}
static Eterm relaxed_equal(BeamProcess *p,Eterm left,Eterm right,int negate)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; int equal=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    if(is_float_term(left) && is_float_term(right)) {
        double a,b; memcpy(&a,boxed_val(left)+1,sizeof(a)); memcpy(&b,boxed_val(right)+1,sizeof(b));
        equal=a==b;
    } else if((is_small(left)||beam_is_big(left)) && is_float_term(right)) {
        double integer,floating; int exact=integer_exact_double(p,left,&integer);
        if(exact<0) return THE_NON_VALUE;
        memcpy(&floating,boxed_val(right)+1,sizeof(floating)); equal=exact==1 && integer==floating;
    } else if(is_float_term(left) && (is_small(right)||beam_is_big(right))) {
        double integer,floating; int exact=integer_exact_double(p,right,&integer);
        if(exact<0) return THE_NON_VALUE;
        memcpy(&floating,boxed_val(left)+1,sizeof(floating)); equal=exact==1 && integer==floating;
    } else {
        BeamAllocStatus status=beam_term_equal(domain,left,right,&equal);
        if(status!=BEAM_ALLOC_OK) {
            BeamAllocStatus failure=beam_alloc_domain_failure(domain);
            if(failure==BEAM_ALLOC_OK) failure=status;
            return allocation_failure(p,failure);
        }
    }
    return (equal!=negate)?am_true:am_false;
}
Eterm beam_bif_seqeq_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return relaxed_equal(p,args[0],args[1],0); }
Eterm beam_bif_sneqeq_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return relaxed_equal(p,args[0],args[1],1); }
static int term_order_rank(Eterm term)
{
    if(is_small(term)||beam_is_big(term)||is_float_term(term)) return 0;
    if(is_atom(term)) return 1;
    if(is_boxed(term)) {
        Uint tag=*boxed_val(term)&_TAG_HEADER_MASK;
        if(tag==REF_SUBTAG || tag==EXTERNAL_REF_SUBTAG) return 2;
        if(tag==FUN_SUBTAG) return 3;
        if(tag==EXTERNAL_PORT_SUBTAG) return 4;
        if(tag==EXTERNAL_PID_SUBTAG) return 5;
        if(tag==ARITYVAL_SUBTAG) return 6;
        if(tag==MAP_SUBTAG) return 7;
        if(tag==HEAP_BITS_SUBTAG || tag==SUB_BITS_SUBTAG) return 10;
    }
    if(is_internal_port(term)) return 4;
    if(is_internal_pid(term)) return 5;
    if(is_nil(term)) return 8;
    if(is_list(term)) return 9;
    return -1;
}
static int compare_ordered_terms(BeamProcess *p,Eterm left,Eterm right,int *order)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; int equal=0;
    BeamAllocStatus status;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
    p->last_native_cost=1;
    status=beam_term_equal(domain,left,right,&equal);
    if(status!=BEAM_ALLOC_OK) {
        BeamAllocStatus failure=beam_alloc_domain_failure(domain);
        if(failure==BEAM_ALLOC_OK) failure=status;
        (void)allocation_failure(p,failure); return 0;
    }
    if(equal) { *order=0; return 1; }
    int left_rank=term_order_rank(left),right_rank=term_order_rank(right);
    if(left_rank<0 || right_rank<0) goto unsupported;
    if(left_rank!=right_rank) { *order=left_rank<right_rank?-1:1; return 1; }
    if(left_rank==0) {
        int left_integer=is_small(left)||beam_is_big(left),right_integer=is_small(right)||beam_is_big(right);
        if(left_integer && right_integer) return compare_integer_terms(p,left,right,order);
        if(is_float_term(left) && is_float_term(right)) {
            double a,b; memcpy(&a,boxed_val(left)+1,sizeof(a)); memcpy(&b,boxed_val(right)+1,sizeof(b));
            *order=a<b?-1:a>b?1:0; return 1;
        }
        if(left_integer && is_float_term(right)) {
            double integer; int exact=integer_exact_double(p,left,&integer);
            double floating; memcpy(&floating,boxed_val(right)+1,sizeof(floating));
            if(exact<0) return 0;
            if(exact==2) { *order=big_is_negative(left)?-1:1; return 1; }
            if(exact!=1) goto unsupported;
            *order=integer<floating?-1:integer>floating?1:0; return 1;
        }
        if(is_float_term(left) && right_integer) {
            double integer; int exact=integer_exact_double(p,right,&integer);
            double floating; memcpy(&floating,boxed_val(left)+1,sizeof(floating));
            if(exact<0) return 0;
            if(exact==2) { *order=big_is_negative(right)?1:-1; return 1; }
            if(exact!=1) goto unsupported;
            *order=floating<integer?-1:floating>integer?1:0; return 1;
        }
    }
    if(left_rank==1) {
        BeamBeamBytes a,b;
        if(beam_atoms_name(p->entry_module->space->atoms,left,&a)!=BEAM_ATOM_OK ||
           beam_atoms_name(p->entry_module->space->atoms,right,&b)!=BEAM_ATOM_OK) goto unsupported;
        size_t compared=a.size<b.size?a.size:b.size;
        if(!beam_work_domain_charge(domain,beam_work_bulk_units(compared))) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
        p->last_native_cost+=beam_work_bulk_units(compared);
        int cmp=compared?memcmp(a.data,b.data,compared):0;
        *order=cmp<0?-1:cmp>0?1:a.size<b.size?-1:a.size>b.size?1:0; return 1;
    }
    if(left_rank==10) {
        BeamBitstringView a,b;
        if(!beam_bitstring_view(left,&a) || !beam_bitstring_view(right,&b)) goto unsupported;
        size_t common=a.bit_size<b.bit_size?a.bit_size:b.bit_size;
        size_t bytes=(common+7)/8;
        if(!beam_work_domain_charge(domain,beam_work_bulk_units(bytes))) { p->status=BEAM_PROCESS_WORK_LIMIT; return 0; }
        p->last_native_cost+=beam_work_bulk_units(bytes);
        *order=beam_bitstrings_compare(a,b);
        return 1;
    }
unsupported:
    p->status=BEAM_PROCESS_REFUSED; return 0;
}
Eterm beam_bif_max_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    int order; (void)pc; p->last_native_cost=0;
    if(!compare_ordered_terms(p,args[0],args[1],&order)) return THE_NON_VALUE;
    /* Native max_2 uses CMP_LT: numerically equal values retain the first
     * operand, including its integer/float representation. No allocation. */
    return order<0?args[1]:args[0];
}
Eterm beam_bif_is_binary_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    return beam_is_binary(args[0])?am_true:am_false;
}
#define BEAM_TYPE_PREDICATE(name, predicate) \
    Eterm beam_bif_##name##_1(BeamProcess *p,Eterm *args,const BeamInstr *pc) { \
        (void)pc; p->last_native_cost=1; \
        if(!beam_work_domain_charge(p->entry_module->space->domain,1)) \
            return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT); \
        Eterm value=args[0]; return (predicate)?am_true:am_false; \
    }
#include "type_predicates.def"
#undef BEAM_TYPE_PREDICATE

/* bif.c:tuple_size_1. The admitted native arity fits a small without allocation. */
Eterm beam_bif_tuple_size_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    _Static_assert(MAX_ARITYVAL<=(Uint)MAX_SMALL,"native tuple arity fits a small");
    (void)pc; p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    if(!is_tuple(args[0])) return fail(p,BEAM_EXC_BADARG);
    return make_small(arityval(*tuple_val(args[0])));
}
Eterm beam_bif_is_atom_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    return is_atom(args[0])?am_true:am_false;
}
typedef enum { BOOLEAN_AND, BOOLEAN_OR, BOOLEAN_XOR } BooleanOperation;
static Eterm boolean_binary(BeamProcess *p,Eterm *args,BooleanOperation operation)
{
    p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    /* Strict operators validate both operands, even false and X / true or X. */
    if((args[0]!=am_true && args[0]!=am_false) || (args[1]!=am_true && args[1]!=am_false)) return fail(p,BEAM_EXC_BADARG);
    int left=args[0]==am_true,right=args[1]==am_true,result;
    switch(operation) {
    case BOOLEAN_AND: result=left && right; break;
    case BOOLEAN_OR: result=left || right; break;
    case BOOLEAN_XOR: result=left!=right; break;
    default: abort();
    }
    return result?am_true:am_false;
}
Eterm beam_bif_and_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return boolean_binary(p,args,BOOLEAN_AND); }
Eterm beam_bif_or_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return boolean_binary(p,args,BOOLEAN_OR); }
Eterm beam_bif_xor_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return boolean_binary(p,args,BOOLEAN_XOR); }
Eterm beam_bif_not_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    if(args[0]==am_true) return am_false;
    if(args[0]==am_false) return am_true;
    return fail(p,BEAM_EXC_BADARG);
}
Eterm beam_bif_is_list_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    return is_list(args[0]) || is_nil(args[0])?am_true:am_false;
}
Eterm beam_bif_is_integer_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    return beam_is_integer(args[0])?am_true:am_false;
}
Eterm beam_bif_is_integer_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    int lower_order,upper_order; (void)pc; p->last_native_cost=0;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    /* OTP validates both bounds before testing the value's type. */
    if(!beam_is_integer(args[1]) || !beam_is_integer(args[2])) return fail(p,BEAM_EXC_BADARG);
    if(!beam_is_integer(args[0])) return am_false;
    if(!compare_integer_terms(p,args[1],args[0],&lower_order) ||
       !compare_integer_terms(p,args[0],args[2],&upper_order)) return THE_NON_VALUE;
    return lower_order<=0 && upper_order<=0?am_true:am_false;
}
Eterm beam_bif_is_record_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    if(!is_atom(args[1])) return fail(p,BEAM_EXC_BADARG);
    if(!is_tuple(args[0])) return am_false;
    Eterm *tuple=tuple_val(args[0]);
    return arityval(*tuple)>=1 && tuple[1]==args[1]?am_true:am_false;
}
Eterm beam_bif_is_record_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    /* OTP 29 validates the size discriminator before inspecting the tag. */
    if(is_atom(args[2])) {
        /* No native-record term representation is admitted by libbeam yet. */
        return am_false;
    }
    if(!is_small(args[2])) return fail(p,BEAM_EXC_BADARG);
    if(!is_atom(args[1])) return am_false;
    Sint arity=signed_val(args[2]);
    if(arity<1 || !is_tuple(args[0])) return am_false;
    Eterm *tuple=tuple_val(args[0]);
    return arityval(*tuple)==(Uint)arity && tuple[1]==args[1]?am_true:am_false;
}
Eterm beam_bif_min_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    int order; (void)pc; p->last_native_cost=0;
    if(!compare_ordered_terms(p,args[0],args[1],&order)) return THE_NON_VALUE;
    return order>0?args[1]:args[0];
}
static Eterm compare_bif(BeamProcess *p,Eterm left,Eterm right,unsigned operation)
{
    int order;
    if(!compare_ordered_terms(p,left,right,&order)) return THE_NON_VALUE;
    int result=operation==0?order>=0:operation==1?order>0:operation==2?order<=0:order<0;
    return result?am_true:am_false;
}
Eterm beam_bif_sge_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return compare_bif(p,args[0],args[1],0); }
Eterm beam_bif_sgt_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return compare_bif(p,args[0],args[1],1); }
Eterm beam_bif_sle_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return compare_bif(p,args[0],args[1],2); }
Eterm beam_bif_slt_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return compare_bif(p,args[0],args[1],3); }
typedef enum { LIST_HEAD=0, LIST_TAIL=1 } ListPart;
static Eterm list_part(BeamProcess *p,Eterm value,ListPart part)
{
    p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->last_native_cost=1;
    if(!is_list(value)) return fail(p,BEAM_EXC_BADARG);
    /* Only the cons is required. An improper tail is still a valid result. */
    return list_val(value)[part];
}
Eterm beam_bif_hd_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return list_part(p,args[0],LIST_HEAD); }
Eterm beam_bif_tl_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return list_part(p,args[0],LIST_TAIL); }
Eterm beam_bif_length_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    size_t count=0; (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    ++p->last_native_cost;
    int counted=proper_list_count(p,args[0],&count);
    if(counted<0) return THE_NON_VALUE;
    if(counted==2) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!counted || count>(size_t)MAX_SMALL) return fail(p,counted?BEAM_EXC_SYSTEM_LIMIT:BEAM_EXC_BADARG);
    return make_small((Sint)count);
}
/* Native erl_bif_guard.c double_to_integer, using independent bounded storage
 * before GC. Preserve the strict native small thresholds, including the boxed
 * negative MIN_SMALL boundary; do not silently normalize that representation. */
static Eterm integer_from_integral_double(double x,Eterm words[17])
{
    if(x<(double)(MAX_SMALL+1) && x>(double)(MIN_SMALL-1)) return make_small((Sint)x);
    int negative=x<0; if(negative) x=-x;
    size_t digits=0; const double base=0x1p64;
    while(x>=1.0) { if(digits==16) return THE_NON_VALUE; x/=base; ++digits; }
    if(!digits) return THE_NON_VALUE;
    for(size_t i=digits;i>0;--i) { x*=base; Uint digit=(Uint)x; words[i]=digit; x-=(double)digit; }
    words[0]=_make_header(digits,negative?NEG_BIG_SUBTAG:POS_BIG_SUBTAG);
    return make_boxed(words);
}
typedef enum { BEAM_ROUND_FLOOR, BEAM_ROUND_CEIL, BEAM_ROUND_TRUNC, BEAM_ROUND_NEAREST } BeamIntegerRounding;
static Eterm rounded_integer(BeamProcess *p,Eterm value,BeamIntegerRounding operation)
{
    p->last_native_cost=1;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    if(beam_is_integer(value)) return value;
    if(!is_float_term(value)) return fail(p,BEAM_EXC_BADARG);
    /* Binary64 has at most sixteen native 64-bit integer digits. Precharge
     * both scaling passes and publication; C stack scratch is fixed-size. */
    if(!beam_work_domain_charge(domain,64)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=64;
    double number; Eterm words[17],result=THE_NON_VALUE; fenv_t previous;
    memcpy(&number,boxed_val(value)+1,sizeof(number));
    if(fegetenv(&previous)) goto environment_failure;
    if(fesetenv(FE_DFL_ENV)) { (void)fesetenv(&previous); goto environment_failure; }
    if(isfinite(number)) {
        double integral;
        switch(operation) {
        case BEAM_ROUND_FLOOR: integral=floor(number); break;
        case BEAM_ROUND_CEIL: integral=ceil(number); break;
        case BEAM_ROUND_TRUNC: integral=number>=0.0?floor(number):ceil(number); break;
        case BEAM_ROUND_NEAREST: integral=round(number); break; /* native ties away from zero */
        default: abort();
        }
        result=integer_from_integral_double(integral,words);
    }
    if(fesetenv(&previous)) goto environment_failure;
    if(is_non_value(result)) return fail(p,BEAM_EXC_BADARG);
    if(is_small(result)) return result;
    return publish_words(p,words,(size_t)(words[0]>>_HEADER_ARITY_OFFS)+1);
environment_failure:
    p->status=BEAM_PROCESS_ENVIRONMENT; return THE_NON_VALUE;
}
Eterm beam_bif_floor_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return rounded_integer(p,args[0],BEAM_ROUND_FLOOR); }
Eterm beam_bif_ceil_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return rounded_integer(p,args[0],BEAM_ROUND_CEIL); }
Eterm beam_bif_trunc_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return rounded_integer(p,args[0],BEAM_ROUND_TRUNC); }
Eterm beam_bif_round_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; return rounded_integer(p,args[0],BEAM_ROUND_NEAREST); }

/* erl_bif_guard.c:float_1, using the owned native big_to_double and a fixed
 * two-word result before moving GC. An existing float is returned unchanged. */
Eterm beam_bif_float_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; Eterm value=args[0]; p->last_native_cost=1;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    if(is_float_term(value)) return value;
    if(!beam_is_integer(value)) return fail(p,BEAM_EXC_BADARG);
    /* At most 64 leading-bit steps, sixteen limbs, rounding, and publication.
     * The converter rejects larger magnitudes before scanning their digits. */
    if(!beam_work_domain_charge(domain,128)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=128;
    fenv_t previous; double number=0; int converted=1;
    if(fegetenv(&previous)) goto environment_failure;
    if(fesetenv(FE_DFL_ENV)) { (void)fesetenv(&previous); goto environment_failure; }
    if(is_small(value)) number=(double)signed_val(value);
    else converted=beam_big_to_double(value,&number)==0;
    if(fesetenv(&previous)) goto environment_failure;
    if(!converted) return fail(p,BEAM_EXC_BADARG);
    Eterm words[2]={_make_header(1,FLOAT_SUBTAG),0}; memcpy(words+1,&number,sizeof(number));
    return publish_words(p,words,2);
environment_failure:
    p->status=BEAM_PROCESS_ENVIRONMENT; return THE_NON_VALUE;
}
Eterm beam_bif_list_to_tuple_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=1; size_t count=0; Eterm tail=args[0];
    while(is_list(tail)) {
        if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        ++p->last_native_cost;
        if(++count>MAX_ARITYVAL) return fail(p,BEAM_EXC_BADARG);
        tail=CDR(list_val(tail));
    }
    if(!is_nil(tail)) return fail(p,BEAM_EXC_BADARG);
    if(!count) return make_tuple(p->entry_module->space->engine->empty_tuple)|TAG_LITERAL_PTR;
    size_t words=count+1,need,collections=p->collections;
    if(!beam_size_add(words,p->heap_reserved,&need)) return allocation_failure(p,BEAM_ALLOC_LIMIT);
    if(!beam_work_domain_charge(domain,words)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=words;
    if(!beam_heap_reserve(p,need,1)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return allocation_failure(p,cause==BEAM_ALLOC_OK?BEAM_ALLOC_LIMIT:cause);
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    /* Proper-list proof survives GC. Reload the root; no guest execution,
     * failure or allocation can intervene during the native shallow copy. */
    Eterm *tuple=p->htop; tail=args[0]; tuple[0]=make_arityval(count);
    for(size_t i=1;i<=count;++i) { Eterm *cell=list_val(tail); tuple[i]=CAR(cell); tail=CDR(cell); }
    p->htop+=words; return make_tuple(tuple);
}
Eterm beam_bif_tuple_to_list_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=1;
    if(!is_tuple(args[0])) return fail(p,BEAM_EXC_BADARG);
    size_t count=arityval(*tuple_val(args[0]));
    if(!count) return NIL;
    size_t words,need,collections=p->collections;
    if(!beam_size_mul(count,2,&words) || !beam_size_add(words,p->heap_reserved,&need))
        return allocation_failure(p,BEAM_ALLOC_LIMIT);
    if(!beam_work_domain_charge(domain,words)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=words;
    if(!beam_heap_reserve(p,need,1)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return allocation_failure(p,cause==BEAM_ALLOC_OK?BEAM_ALLOC_LIMIT:cause);
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    /* Reservation can move the source. No fallible step or collection follows
     * this reload; build backwards without changing or deep-copying elements. */
    Eterm *source=tuple_val(args[0]),*hp=p->htop,result=NIL;
    for(size_t i=count;i>0;--i) { result=CONS(hp,source[i],result); hp+=2; }
    p->htop=hp; return result;
}
Eterm beam_bif_make_tuple_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=0;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=1;
    if(!is_small(args[0]) || signed_val(args[0])<0 || (Uint)signed_val(args[0])>MAX_ARITYVAL)
        return fail(p,BEAM_EXC_BADARG);
    size_t count=(size_t)signed_val(args[0]);
    /* Worlds/processes retain their Engine, so this immutable, namespace-free
     * native singleton outlives every guest reference without an extra lease. */
    if(!count) return make_tuple(p->entry_module->space->engine->empty_tuple)|TAG_LITERAL_PTR;
    size_t words=count+1,need,collections=p->collections;
    if(!beam_size_add(words,p->heap_reserved,&need)) return allocation_failure(p,BEAM_ALLOC_LIMIT);
    if(!beam_work_domain_charge(domain,words)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost+=words;
    if(!beam_heap_reserve(p,need,2)) {
        BeamAllocStatus cause=beam_alloc_domain_failure(domain);
        return allocation_failure(p,cause==BEAM_ALLOC_OK?BEAM_ALLOC_LIMIT:cause);
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm *tuple=p->htop,value=args[1]; tuple[0]=make_arityval(count);
    for(size_t i=1;i<=count;++i) tuple[i]=value;
    p->htop+=words; return make_tuple(tuple);
}
Eterm beam_bif_setelement_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    /* Heavy-BIF trampolines pass the process's moving X roots, never copied
     * C operands. Re-read both tuple and replacement after heap reservation. */
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    if(!is_small(args[0]) || !is_tuple(args[1])) return fail(p,BEAM_EXC_BADARG);
    Sint index=signed_val(args[0]); size_t arity=arityval(*tuple_val(args[1]));
    if(index<1 || (Uint)index>arity) return fail(p,BEAM_EXC_BADARG);
    size_t words,need,collections=p->collections;
    if(!beam_size_add(arity,1,&words) || !beam_size_add(words,p->heap_reserved,&need))
        return allocation_failure(p,BEAM_ALLOC_LIMIT);
    BeamAllocDomain *domain=p->entry_module->space->domain;
    p->last_native_cost+=beam_work_bulk_units(words);
    if(!beam_work_domain_charge(domain,p->last_native_cost)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    Eterm *result=p->htop;
    memcpy(result,tuple_val(p->reg[1]),words*sizeof(Eterm));
    result[index]=p->reg[2]; p->htop+=words;
    return make_tuple(result);
}
Eterm beam_bif_insert_element_3(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    (void)pc; p->last_native_cost=1;
    if(args!=p->reg) { p->status=BEAM_PROCESS_INVALID; return THE_NON_VALUE; }
    if(!is_small(args[0]) || !is_tuple(args[1])) return fail(p,BEAM_EXC_BADARG);
    Sint index=signed_val(args[0]); size_t old_arity=arityval(*tuple_val(args[1]));
    if(index<1 || (Uint)index>old_arity+1 || old_arity==MAX_ARITYVAL) return fail(p,BEAM_EXC_BADARG);
    size_t new_arity=old_arity+1,words,need,collections=p->collections;
    if(!beam_size_add(new_arity,1,&words) || !beam_size_add(words,p->heap_reserved,&need))
        return allocation_failure(p,BEAM_ALLOC_LIMIT);
    BeamAllocDomain *domain=p->entry_module->space->domain;
    uint64_t cost=words+beam_work_bulk_units(words);
    if(!beam_work_domain_charge(domain,cost)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    p->last_native_cost=cost;
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    const Eterm *source=tuple_val(p->reg[1]); Eterm *result=p->htop;
    result[0]=make_arityval(new_arity);
    for(size_t i=1;i<(size_t)index;++i) result[i]=source[i];
    result[index]=p->reg[2];
    for(size_t i=(size_t)index+1;i<=new_arity;++i) result[i]=source[i-1];
    p->htop+=words; return make_tuple(result);
}
Eterm beam_bif_abs_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm value=args[0],words[2]; (void)pc; p->last_native_cost=1;
    BeamAllocDomain *domain=p->entry_module->space->domain;
    if(!beam_work_domain_charge(domain,1)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
    if(is_small(value)) {
        Sint integer=signed_val(value),magnitude=integer<0?-integer:integer;
        if(IS_SSMALL(magnitude)) return make_small(magnitude);
        beam_small_to_big(magnitude,words); return publish_words(p,words,2);
    }
    if(beam_is_big(value)) {
        if(!big_is_negative(value)) return value;
        size_t count=beam_big_size(value)+1,bytes;
        if(!beam_work_domain_charge(domain,2*(uint64_t)count)) return allocation_failure(p,BEAM_ALLOC_WORK_LIMIT);
        p->last_native_cost+=2*beam_work_bulk_units(count);
        if(!beam_size_mul(count,sizeof(Eterm),&bytes)) return allocation_failure(p,BEAM_ALLOC_LIMIT);
        Eterm *copy; BeamAllocStatus status=beam_alloc_domain_allocate(domain,bytes,(void **)&copy);
        if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
        /* Independent numeric payload survives moving collection even when
         * the native BIF group passed operands in its local tmp_reg array. */
        memcpy(copy,boxed_val(value),bytes); copy[0]=_make_header(count-1,POS_BIG_SUBTAG);
        Eterm result=publish_words(p,copy,count); beam_release(domain,copy); return result;
    }
    if(is_float_term(value)) {
        Uint bits=boxed_val(value)[1],magnitude=bits&UINT64_C(0x7fffffffffffffff);
        /* Native abs copies both signed zeros and negative finite floats,
         * but returns positive nonzero values. Clearing the sign bit needs
         * no floating-environment mutation or rounding. NaNs, if presented
         * internally, preserve the native comparison-false return path. */
        if((!(bits>>63) && magnitude) || magnitude>UINT64_C(0x7ff0000000000000)) return value;
        words[0]=_make_header(1,FLOAT_SUBTAG); words[1]=magnitude;
        return publish_words(p,words,2);
    }
    return fail(p,BEAM_EXC_BADARG);
}
Eterm beam_bif_element_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    Eterm index=args[0],tuple=args[1]; (void)pc; p->last_native_cost=1;
    if(!is_small(index) || !is_tuple(tuple)) return fail(p,BEAM_EXC_BADARG);
    Sint position=signed_val(index); Eterm *elements=tuple_val(tuple);
    Uint arity=arityval(elements[0]);
    if(position<1 || (Uint)position>arity) return fail(p,BEAM_EXC_BADARG);
    return elements[position];
}
Eterm beam_bif_split_binary_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    BeamBitstringView view; size_t total,prefix_size,suffix_size,prefix_bits,suffix_bits;
    size_t prefix_words,suffix_words,need,source_bytes; Sint position;
    unsigned char *copy=NULL; void *memory=NULL; BeamAllocStatus status;
    Eterm prefix,suffix,*tuple; (void)pc; p->last_native_cost=1;
    if(!beam_bitstring_view(args[0],&view) || (view.bit_size&7) || !is_small(args[1])) return fail(p,BEAM_EXC_BADARG);
    total=view.bit_size/8; position=signed_val(args[1]);
    if(position<0 || (Uint)position>total) return fail(p,BEAM_EXC_BADARG);
    prefix_size=(size_t)position; suffix_size=total-prefix_size;
    if(!beam_size_mul(prefix_size,8,&prefix_bits) || !beam_size_mul(suffix_size,8,&suffix_bits) ||
       !(prefix_words=beam_bitstring_heap_words(prefix_bits)) || !(suffix_words=beam_bitstring_heap_words(suffix_bits)) ||
       !beam_size_add(prefix_words,suffix_words,&need) || !beam_size_add(need,3,&need) ||
       !beam_size_add(need,p->heap_reserved,&need)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(total && !beam_work_domain_charge(domain,1+beam_work_bulk_units(total))) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=beam_work_bulk_units(total);
    if(total) {
        status=beam_alloc_domain_allocate(domain,total,(void **)&memory);
        if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
        copy=memory;
        if(!beam_size_add(view.bit_offset,view.bit_size,&source_bytes) ||
           !beam_size_add(source_bytes,7,&source_bytes) ||
           (prefix_bits && !beam_bits_copy(view.data,source_bytes/8,view.bit_offset,copy,total,0,prefix_bits)) ||
           (suffix_bits && !beam_bits_copy(view.data,source_bytes/8,view.bit_offset+prefix_bits,copy+prefix_size,suffix_size,0,suffix_bits))) {
            if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
            return fail(p,BEAM_EXC_BADARG);
        }
    }
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) {
        if(memory && beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
        return allocation_failure(p,beam_alloc_domain_failure(domain));
    }
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    status=beam_bitstring_build(domain,&p->off_heap,&p->htop,copy,prefix_bits,0,&prefix);
    if(status==BEAM_ALLOC_OK)
        status=beam_bitstring_build(domain,&p->off_heap,&p->htop,copy?copy+prefix_size:NULL,suffix_bits,0,&suffix);
    if(memory && beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    tuple=p->htop; tuple[0]=make_arityval(2); tuple[1]=prefix; tuple[2]=suffix; p->htop+=3;
    return make_tuple(tuple);
}
static int proper_list_count(BeamProcess *p,Eterm list,size_t *count)
{
    BeamAllocDomain *domain=p->entry_module->space->domain; size_t length=0;
    while(is_list(list)) {
        if(length==SIZE_MAX) return 2;
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return -1; }
        ++p->last_native_cost; ++length; list=CDR(list_val(list));
    }
    *count=length; return is_nil(list)?1:0;
}
Eterm beam_bif_minusminus_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm *left_items,*right_items,*cells,*previous=NULL,*first=NULL;
    unsigned char *removed; size_t left_count=0,right_count=0,left_bytes,right_bytes,total_bytes;
    size_t words,need,copy_work,work,survivors; void *memory=NULL; BeamAllocStatus status;
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    int counted=proper_list_count(p,args[0],&left_count);
    if(counted<0) return THE_NON_VALUE;
    if(counted==2) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!counted) return fail(p,BEAM_EXC_BADARG);
    counted=proper_list_count(p,args[1],&right_count);
    if(counted<0) return THE_NON_VALUE;
    if(counted==2) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!counted) return fail(p,BEAM_EXC_BADARG);
    if(!left_count) return NIL;
    if(!beam_size_mul(left_count,sizeof(Eterm),&left_bytes) ||
       !beam_size_mul(right_count,sizeof(Eterm),&right_bytes) ||
       !beam_size_add(left_bytes,right_bytes,&total_bytes) ||
       !beam_size_add(total_bytes,left_count,&total_bytes) ||
       !beam_size_mul(left_count,2,&words) || !beam_size_add(words,p->heap_reserved,&need) ||
       !beam_size_add(left_count,right_count,&copy_work) || !beam_size_add(copy_work,left_count,&work))
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,work)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=work;
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG)) return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    status=beam_alloc_domain_allocate(domain,total_bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    left_items=memory; right_items=(Eterm *)((unsigned char *)memory+left_bytes);
    removed=(unsigned char *)memory+left_bytes+right_bytes; memset(removed,0,left_count);
    Eterm list=args[0];
    for(size_t i=0;i<left_count;++i) { left_items[i]=CAR(list_val(list)); list=CDR(list_val(list)); }
    list=args[1];
    for(size_t i=0;i<right_count;++i) { right_items[i]=CAR(list_val(list)); list=CDR(list_val(list)); }
    survivors=left_count;
    for(size_t j=0;j<right_count;++j) for(size_t i=0;i<left_count;++i) {
        if(!beam_work_domain_charge(domain,1)) {
            if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
            p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
        }
        ++p->last_native_cost;
        if(removed[i]) continue;
        int equal=0; status=beam_term_equal(domain,left_items[i],right_items[j],&equal);
        if(status!=BEAM_ALLOC_OK) {
            BeamAllocStatus failure=beam_alloc_domain_failure(domain);
            if(failure==BEAM_ALLOC_OK) failure=status;
            if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
            return allocation_failure(p,failure);
        }
        if(equal) { removed[i]=1; --survivors; break; }
    }
    cells=p->htop;
    for(size_t i=0;i<left_count;++i) if(!removed[i]) {
        if(!beam_work_domain_charge(domain,1)) {
            if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
            p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
        }
        ++p->last_native_cost; cells[0]=left_items[i]; cells[1]=NIL;
        if(previous) previous[1]=make_list(cells); else first=cells;
        previous=cells; cells+=2;
    }
    if(previous) previous[1]=NIL;
    p->htop=cells;
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return survivors?make_list(first):NIL;
}
Eterm beam_bif_plusplus_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm source=args[0],tail; Eterm *first=NULL,*previous=NULL,*cell,*hp;
    size_t count=0,words,need;
    (void)pc; p->last_native_cost=0;
    if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1;
    while(is_list(source)) {
        if(count==SIZE_MAX/2) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
        if(!beam_work_domain_charge(domain,1)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
        ++p->last_native_cost; ++count; source=CDR(list_val(source));
    }
    if(!is_nil(source)) return fail(p,BEAM_EXC_BADARG);
    if(!count) return args[1];
    if(!beam_work_domain_charge(domain,count)) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost+=count;
    if(!beam_size_mul(count,2,&words) || !beam_size_add(words,p->heap_reserved,&need)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    size_t collections=p->collections;
    if(!beam_heap_reserve(p,need,MAX_REG))
        return allocation_failure(p,beam_alloc_domain_failure(domain));
    if(p->collections!=collections) p->last_native_cost+=p->last_gc_cost;
    source=args[0]; tail=args[1]; hp=p->htop;
    while(is_list(source)) {
        cell=list_val(source); hp[0]=cell[0]; hp[1]=NIL;
        if(previous) previous[1]=make_list(hp); else first=hp;
        previous=hp; hp+=2; source=cell[1];
    }
    previous[1]=tail; p->htop=hp;
    return make_list(first);
}
static Eterm integer_bitwise(BeamProcess *p,Eterm left,Eterm right,unsigned operation)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm small_left[2],small_right[2],*scratch,result;
    size_t count,words,bytes; void *memory=NULL; BeamAllocStatus status;
    if(!(is_small(left)||beam_is_big(left)) || !(is_small(right)||beam_is_big(right))) return fail(p,BEAM_EXC_BADARITH);
    if(is_small(left) && is_small(right)) {
        Sint a=signed_val(left),b=signed_val(right);
        return make_small(operation==0?(a&b):operation==1?(a|b):(a^b));
    }
    if(is_small(left)) left=beam_small_to_big(signed_val(left),small_left);
    if(is_small(right)) right=beam_small_to_big(signed_val(right),small_right);
    count=(beam_big_size(left)>beam_big_size(right)?beam_big_size(left):beam_big_size(right))+1;
    if(!beam_size_mul(count,3,&words) || !beam_size_add(words,2,&words) ||
       !beam_size_mul(words,sizeof(Eterm),&bytes)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,1+words+beam_work_bulk_units(bytes))) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1+words;
    status=beam_alloc_domain_allocate(domain,bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    scratch=memory; result=beam_big_bitwise(left,right,operation,scratch,words);
    if(is_nil(result)) {
        if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    }
    if(!is_small(result)) result=publish_words(p,boxed_val(result),beam_big_size(result)+1);
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
}
Eterm beam_bif_band_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return integer_bitwise(p,args[0],args[1],0); }
Eterm beam_bif_bor_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return integer_bitwise(p,args[0],args[1],1); }
Eterm beam_bif_bxor_2(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{ (void)pc; p->last_native_cost=0; return integer_bitwise(p,args[0],args[1],2); }
Eterm beam_bif_bnot_1(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    BeamAllocDomain *domain=p->entry_module->space->domain;
    Eterm value=args[0],*scratch,result; size_t count,words,bytes;
    void *memory=NULL; BeamAllocStatus status;
    (void)pc; p->last_native_cost=0;
    if(is_small(value)) return make_small(~signed_val(value));
    if(!beam_is_big(value)) return fail(p,BEAM_EXC_BADARITH);
    count=beam_big_size(value)+1;
    if(!beam_size_mul(count,2,&words) || !beam_size_add(words,2,&words) ||
       !beam_size_mul(words,sizeof(Eterm),&bytes)) return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    if(!beam_work_domain_charge(domain,1+words+beam_work_bulk_units(bytes))) { p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE; }
    p->last_native_cost=1+words;
    status=beam_alloc_domain_allocate(domain,bytes,&memory);
    if(status!=BEAM_ALLOC_OK) return allocation_failure(p,status);
    scratch=memory; result=beam_big_bnot(value,scratch,words);
    if(is_nil(result)) {
        if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
        return fail(p,BEAM_EXC_SYSTEM_LIMIT);
    }
    if(!is_small(result)) result=publish_words(p,boxed_val(result),beam_big_size(result)+1);
    if(beam_alloc_domain_release(domain,memory)!=BEAM_ALLOC_OK) abort();
    return result;
}
