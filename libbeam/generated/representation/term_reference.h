/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Exact declarations selected from pinned OTP for flat-64 reference probes.
 * See source manifests under libbeam/core/otp/. Not a capability grant.
 */
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
typedef uintptr_t Eterm; typedef uintptr_t Uint; typedef intptr_t Sint;
#define SWORD_CONSTANT(x) ((Sint)(x))
#define ASSERT(x) assert(x)
#define _ET_APPLY(f,x) _unchecked_##f(x)
#  define TAG_PTR_MASK__	0x7
#    define TAG_LITERAL_PTR	0x4
#define _TAG_PRIMARY_SIZE	2
#define _TAG_PRIMARY_MASK	0x3
#define TAG_PRIMARY_HEADER	0x0
#define TAG_PRIMARY_LIST	0x1
#define TAG_PRIMARY_BOXED	0x2
#define TAG_PRIMARY_IMMED1	0x3
#define _TAG_IMMED1_SIZE	4
#define _TAG_IMMED1_MASK	0xF
#define _TAG_IMMED1_IMMED2	((0x2 << _TAG_PRIMARY_SIZE) | TAG_PRIMARY_IMMED1)
#define _TAG_IMMED1_SMALL	((0x3 << _TAG_PRIMARY_SIZE) | TAG_PRIMARY_IMMED1)
#define _TAG_IMMED2_SIZE	6
#define _TAG_IMMED2_MASK	0x3F
#define _TAG_IMMED2_ATOM	((0x0 << _TAG_IMMED1_SIZE) | _TAG_IMMED1_IMMED2)
#define _TAG_IMMED2_NIL		((0x3 << _TAG_IMMED1_SIZE) | _TAG_IMMED1_IMMED2)
#define _TAG_HEADER_MASK        0x3F
#define _HEADER_ARITY_OFFS      6
#define __MAKE_SUBTAG(Pattern)                                                \
     (((Pattern) << _TAG_PRIMARY_SIZE) & _TAG_HEADER_MASK)
#define ARITYVAL_SUBTAG        __MAKE_SUBTAG(0x0) /* Tuple */
#define FLOAT_SUBTAG           __MAKE_SUBTAG(0x6)
#define POS_BIG_SUBTAG         __MAKE_SUBTAG(0x2)
#define NEG_BIG_SUBTAG         __MAKE_SUBTAG(0x3)
#define REF_SUBTAG             __MAKE_SUBTAG(0x4)
#define FUN_SUBTAG             __MAKE_SUBTAG(0x5)
#define RECORD_SUBTAG          __MAKE_SUBTAG(0x7)
#define HEAP_BITS_SUBTAG       __MAKE_SUBTAG(0x8)
#define SUB_BITS_SUBTAG        __MAKE_SUBTAG(0x9)
#define BIN_REF_SUBTAG         __MAKE_SUBTAG(0xA)
#define MAP_SUBTAG             __MAKE_SUBTAG(0xB)
#define EXTERNAL_PID_SUBTAG    __MAKE_SUBTAG(0xC)
#define EXTERNAL_PORT_SUBTAG   __MAKE_SUBTAG(0xD)
#define EXTERNAL_REF_SUBTAG    __MAKE_SUBTAG(0xE)
#define _TAG_HEADER_ARITYVAL       (TAG_PRIMARY_HEADER|ARITYVAL_SUBTAG)
#define _TAG_HEADER_FLOAT          (TAG_PRIMARY_HEADER|FLOAT_SUBTAG)
#define _make_header(sz,tag) ((Uint)(((Uint)(sz) << _HEADER_ARITY_OFFS) + (tag)))
#define NIL		((Eterm)(_TAG_IMMED2_NIL))
#define SMALL_BITS	(64-4)
#define MAX_SMALL	((SWORD_CONSTANT(1) << (SMALL_BITS-1))-1)
#define MIN_SMALL	(-(SWORD_CONSTANT(1) << (SMALL_BITS-1)))
#define MAX_ARITYVAL            ((((Uint)1) << 24) - 1)
#define make_small(x)	(((Uint)(x) << _TAG_IMMED1_SIZE) + _TAG_IMMED1_SMALL)
#define is_small(x)	(((x) & _TAG_IMMED1_MASK) == _TAG_IMMED1_SMALL)
#define make_atom(x)  ((Eterm)(((x) << _TAG_IMMED2_SIZE) + _TAG_IMMED2_ATOM))
#define is_atom(x)	(((x) & _TAG_IMMED2_MASK) == _TAG_IMMED2_ATOM)
#define _unchecked_signed_val(x)	((Sint)(x) >> _TAG_IMMED1_SIZE)
#define signed_val(x)	_ET_APPLY(signed_val,(x))
#define _unchecked_atom_val(x)	((x) >> _TAG_IMMED2_SIZE)
#define atom_val(x)	_ET_APPLY(atom_val,(x))
#define make_arityval(sz)	(ASSERT((sz) <= MAX_ARITYVAL), \
                                 ASSERT((sz) > 0),                     \
                                 _make_header((sz),_TAG_HEADER_ARITYVAL))
#define make_arityval_zero()	(_make_header(0,_TAG_HEADER_ARITYVAL))
#define _unchecked_arityval(x)	((x) >> _HEADER_ARITY_OFFS)
#define arityval(x)		_ET_APPLY(arityval,(x))
#define _unchecked_make_boxed(x) ((Uint)(x) + TAG_PRIMARY_BOXED)
#define make_boxed(x)		_ET_APPLY(make_boxed,(x))
#define _unchecked_ptr_val(x)	((Eterm*) ((x) & ~((Uint) TAG_PTR_MASK__)))
#define _unchecked_boxed_val(x) _unchecked_ptr_val(x)
#define boxed_val(x)		_ET_APPLY(boxed_val,(x))
#define _unchecked_make_list(x)	((Uint)(x) + TAG_PRIMARY_LIST)
#define make_list(x)		_ET_APPLY(make_list,(x))
#define _unchecked_list_val(x) _unchecked_ptr_val(x)
#define list_val(x)		_ET_APPLY(list_val,(x))
#define make_tuple(x)	make_boxed((x))
#define TUPLE2(t,e1,e2) \
        ((t)[0] = make_arityval(2), \
        (t)[1] = (e1), \
        (t)[2] = (e2), \
        make_tuple(t))
#define CAR(x)  ((x)[0])
#define CDR(x)  ((x)[1])
#define CONS(hp, car, cdr) \
        (CAR(hp)=(car), CDR(hp)=(cdr), make_list(hp))
#ifndef NDEBUG
#define THE_NON_VALUE	_make_header(0,_TAG_HEADER_FLOAT)
#else
#define THE_NON_VALUE	(TAG_PRIMARY_HEADER)
#endif
