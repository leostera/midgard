/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_PROCESS_H
#define LIBBEAM_CORE_PROCESS_H
#include "code.h"
typedef struct BeamProcess BeamProcess;
/* NO_MEMORY, LIMIT, REFUSED and ENVIRONMENT are terminal infrastructure
 * outcomes, not guest exceptions or false guard results. */
typedef enum { BEAM_PROCESS_READY, BEAM_PROCESS_YIELDED, BEAM_PROCESS_DONE,
               BEAM_PROCESS_EXCEPTION, BEAM_PROCESS_NO_MEMORY, BEAM_PROCESS_INVALID,
               BEAM_PROCESS_LIMIT, BEAM_PROCESS_REFUSED, BEAM_PROCESS_ENVIRONMENT, BEAM_PROCESS_WORK_LIMIT, BEAM_PROCESS_CAPABILITY_DENIED } BeamProcessStatus;
/* Internal synchronous executor, not host API success or a scheduler. Entry,
 * registers, stack, result and literal roots retain actual code until free.
 * Initial Eterm arguments are namespace-relative immediate values only.
 * No tenant TLS or implicit services. */
BeamProcessStatus beam_process_create(const BeamCodeEntry *,const Eterm *,size_t,size_t initial_heap_words,BeamProcess **);
/* Real copied byte input for arity-one BEAM invocation; ordinary heap/refc
 * binary construction. Does not yet implement the public asynchronous Call. */
BeamProcessStatus beam_process_create_binary(const BeamCodeEntry *,const void *,size_t bytes,
                                        size_t initial_heap_words,BeamProcess **);
BeamProcessStatus beam_process_run(BeamProcess *,size_t instruction_budget,unsigned reductions);
/* Full collection, including finished result roots. On allocation failure the
 * old heap/stack/registers are unchanged. Caller may retry. */
BeamProcessStatus beam_process_collect(BeamProcess *,size_t needed_words);
void beam_process_destroy(BeamProcess *);
/* Borrowed until next mutating/collecting call or destruction. */
Eterm beam_process_result(const BeamProcess *);
/* Compatibility shorthand category atom, separate from the native expanded
 * value. Extended info is a retained payload, NOT a captured stacktrace.
 * All return THE_NON_VALUE unless the process has a terminal exception;
 * info also requires EXF_HAS_EXT_INFO. No catch/unwind capability implied. */
Eterm beam_process_exception(const BeamProcess *);
Eterm beam_process_exception_value(const BeamProcess *);
Eterm beam_process_exception_info(const BeamProcess *);
size_t beam_process_collections(const BeamProcess *);
#endif
