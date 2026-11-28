/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_EXECUTOR_H
#define LIBBEAM_CORE_EXECUTOR_H
#include "beam_process.h"
typedef struct BeamTask BeamTask;
typedef enum {
    BEAM_TASK_PENDING, BEAM_TASK_DONE, BEAM_TASK_EXCEPTION, BEAM_TASK_NO_MEMORY,
    BEAM_TASK_CANCELLED, BEAM_TASK_LIMIT, BEAM_TASK_REFUSED, BEAM_TASK_ENVIRONMENT,
    BEAM_TASK_MEMORY_LIMIT, BEAM_TASK_WORK_LIMIT, BEAM_TASK_CAPABILITY_DENIED
} BeamTaskStatus;
/* Internal asynchronous execution boundary, not the public Call transport.
 * Lazy worker threads per Engine; a raw task belongs to no world and runs under
 * the Engine mutex. Tasks retain actual processes/code until release;
 * cancellation waits for a dispatch safepoint, then destroys the process.
 * Control calls remain serialized on the host. Raw code/heap/domain APIs on this
 * Engine must be protected by beam_engine_enter/leave once a worker exists. */
BeamEngineStatus beam_task_create_binary(BeamEngine *,const BeamCodeEntry *,const void *,size_t,BeamTask **);
BeamTaskStatus beam_task_status(BeamTask *);
typedef struct { BeamTaskStatus status; size_t collections; int waiting; } BeamTaskObservation;
/* Scalar snapshot only; never exposes a process or a moving root. */
BeamTaskObservation beam_task_observe(BeamTask *);
/* Borrowed terminal roots, valid until cancellation/release; no raw host ABI. */
Eterm beam_task_result(BeamTask *);
Eterm beam_task_exception(BeamTask *);
void beam_task_cancel(BeamTask *);
void beam_task_release(BeamTask *);
/* A host freeze for raw C consumers: waits until no world is running and keeps
 * every worker from taking one. Not reentrant, not a tenant API. */
void beam_engine_enter(BeamEngine *);
void beam_engine_leave(BeamEngine *);
#endif
