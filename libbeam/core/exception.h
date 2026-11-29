/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native error.h encoding. Identities confer no execution capability.
 */
#ifndef LIBBEAM_CORE_EXCEPTION_H
#define LIBBEAM_CORE_EXCEPTION_H
#include "alloc.h"
#include "term.h"
typedef struct BeamProcess BeamProcess;
#define BEAM_EXTAG_OFFSET 0
#define BEAM_EXTAG_BITS 2
#define BEAM_EXTAG_ERROR 0
#define BEAM_EXTAG_EXIT 1
#define BEAM_EXTAG_THROWN 2
#define BEAM_NUMBER_EXC_TAGS 3
#define BEAM_EXC_CLASSBITS ((1<<BEAM_EXTAG_BITS)-1)
#define BEAM_GET_EXC_CLASS(x) ((x)&BEAM_EXC_CLASSBITS)
#define BEAM_EXF_OFFSET BEAM_EXTAG_BITS
#define BEAM_EXF_BITS 8
#define BEAM_EXF_PANIC (1<<(0+BEAM_EXF_OFFSET))
#define BEAM_EXF_THROWN (1<<(1+BEAM_EXF_OFFSET))
#define BEAM_EXF_LOG (1<<(2+BEAM_EXF_OFFSET))
#define BEAM_EXF_NATIVE (1<<(3+BEAM_EXF_OFFSET))
#define BEAM_EXF_SAVETRACE (1<<(4+BEAM_EXF_OFFSET))
#define BEAM_EXF_ARGLIST (1<<(5+BEAM_EXF_OFFSET))
#define BEAM_EXF_RESTORE_NFUNC (1<<(6+BEAM_EXF_OFFSET))
#define BEAM_EXF_HAS_EXT_INFO (1<<(7+BEAM_EXF_OFFSET))
#define BEAM_EXC_FLAGBITS (((1<<(BEAM_EXF_BITS+BEAM_EXF_OFFSET))-1)&~((1<<BEAM_EXF_OFFSET)-1))
#define BEAM_EXF_PRIMARY (BEAM_EXF_PANIC|BEAM_EXF_THROWN|BEAM_EXF_LOG|BEAM_EXF_NATIVE)
#define BEAM_PRIMARY_EXCEPTION(x) ((x)&(BEAM_EXF_PRIMARY|BEAM_EXC_CLASSBITS))
#define BEAM_NATIVE_EXCEPTION(x) ((x)|BEAM_EXF_NATIVE)
#define BEAM_EXC_OFFSET (BEAM_EXF_OFFSET+BEAM_EXF_BITS)
#define BEAM_EXC_BITS 5
#define BEAM_EXC_INDEXBITS (((1<<(BEAM_EXC_BITS+BEAM_EXC_OFFSET))-1)&~((1<<BEAM_EXC_OFFSET)-1))
#define BEAM_GET_EXC_INDEX(x) (((x)&BEAM_EXC_INDEXBITS)>>BEAM_EXC_OFFSET)
#define BEAM_EXC_NULL 0
#define BEAM_EXC_PRIMARY BEAM_EXF_SAVETRACE
#define BEAM_EXC_ERROR (BEAM_EXC_PRIMARY|BEAM_EXTAG_ERROR|BEAM_EXF_LOG)
#define BEAM_EXC_EXIT (BEAM_EXC_PRIMARY|BEAM_EXTAG_EXIT)
#define BEAM_EXC_THROWN (BEAM_EXC_PRIMARY|BEAM_EXTAG_THROWN|BEAM_EXF_THROWN)
#define BEAM_EXC_ERROR_2 (BEAM_EXC_ERROR|BEAM_EXF_ARGLIST)
#define BEAM_EXC_ERROR_3 (BEAM_EXC_ERROR|BEAM_EXF_ARGLIST|BEAM_EXF_HAS_EXT_INFO)
#define BEAM_EXC_NORMAL ((1<<BEAM_EXC_OFFSET)|BEAM_EXC_EXIT)
#define BEAM_EXC_INTERNAL_ERROR ((2<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR|BEAM_EXF_PANIC)
#define BEAM_EXC_BADARG ((3<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADARITH ((4<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADMATCH ((5<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_FUNCTION_CLAUSE ((6<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_CASE_CLAUSE ((7<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_IF_CLAUSE ((8<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_UNDEF ((9<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADFUN ((10<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADARITY ((11<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_TIMEOUT_VALUE ((12<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_NOPROC ((13<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_NOTALIVE ((14<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_SYSTEM_LIMIT ((15<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_TRY_CLAUSE ((16<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_NOTSUP ((17<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADMAP ((18<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADKEY ((19<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADRECORD ((20<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_BADFIELD ((21<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_EXC_NOVALUE ((22<<BEAM_EXC_OFFSET)|BEAM_EXC_ERROR)
#define BEAM_NUMBER_EXIT_CODES 23
#define BEAM_TRAP (1<<BEAM_EXC_OFFSET)
/* Field/range validation only; not permission to raise a class, use a flag,
 * call a native function or admit an instruction. NULL/TRAP are not errors. */
int beam_exception_code_valid(Uint);
/* Native shorthand descriptor/class tables; primary index has no shorthand. */
Eterm beam_exception_atom(Uint);
Eterm beam_exception_class(Uint);
/* Native expand_error_value, with fallible final reservation and explicit
 * rooting of the incoming owned value (already unwrapped by the caller if
 * an arglist wrapper exists). Output is stable/non-overlapping and unchanged
 * on refusal. Preserves reason, pending value and heap credit.
 * No stacktrace, catch/unwind, promotion of uncaught throws or terminal state
 * transition is performed here. Internal-error/panic codes are refused. */
BeamAllocStatus beam_exception_expand(BeamProcess *,Uint,Eterm,Eterm *);
#endif
