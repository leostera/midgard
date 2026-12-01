/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_WORLD_H
#define LIBBEAM_CORE_WORLD_H
#include "engine.h"
#include "load_report.h"
#include "capability.h"
#include "native.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BeamWorld BeamWorld;
typedef struct BeamCall BeamCall;
typedef struct BeamReclamation BeamReclamation;
typedef enum { BEAM_WORLD_ON_LOAD_REJECT, BEAM_WORLD_ON_LOAD_DEFER_DENIED_NIF } BeamWorldOnLoadPolicy;
typedef enum {
    BEAM_WORLD_OK, BEAM_WORLD_PENDING, BEAM_WORLD_INVALID, BEAM_WORLD_INVALID_STATE,
    BEAM_WORLD_CLOSED, BEAM_WORLD_FULL, BEAM_WORLD_LIMIT, BEAM_WORLD_NO_MEMORY,
    BEAM_WORLD_BAD_BEAM, BEAM_WORLD_UNSUPPORTED, BEAM_WORLD_NOT_FOUND,
    BEAM_WORLD_EXCEPTION, BEAM_WORLD_CANCELLED, BEAM_WORLD_BAD_RESULT,
    BEAM_WORLD_RESOURCE_LIMIT, BEAM_WORLD_EXECUTION_REFUSED, BEAM_WORLD_ENVIRONMENT,
    BEAM_WORLD_MEMORY_LIMIT, BEAM_WORLD_WORK_LIMIT, BEAM_WORLD_CAPABILITY_DENIED
} BeamWorldStatus;
typedef struct { const unsigned char *data; size_t size; } BeamBytesView;
#define BEAM_CALL_BYTES_LIMIT (64u * 1024u)
#define BEAM_CALL_COUNT_LIMIT 64u
#define BEAM_CALL_QUEUE_LIMIT (1024u * 1024u)

/* Serialized host control. Actual guest execution occurs only on the Engine
 * worker. Opaque handles retain finite control state, not reclaimed VM storage. */
typedef struct { BeamResourceLimits limits; size_t current,peak; int closed; } BeamWorldResourceUsage;
BeamWorldStatus beam_world_create_with_overrides(BeamEngine *,const BeamResourceOverrides *,BeamWorld **);
BeamWorldStatus beam_world_create(BeamEngine *,BeamWorld **);
/* Virtual time is opt-in per world. Advance is monotonic and wakes the serialized worker. */
BeamWorldStatus beam_world_advance_time(BeamWorld *,uint64_t milliseconds);
/* Read-only accounting also works on a retained closed control. */
BeamWorldStatus beam_world_resource_usage(BeamWorld *,BeamWorldResourceUsage *);
/* Diagnostic stage points only to static runtime metadata, never guest/arena
 * storage. Offset is an import-table index for "unresolved import", otherwise
 * the loader's byte/instruction location. It remains valid after rollback. */
typedef BeamLoadReport BeamWorldLoadReport;
BeamWorldStatus beam_world_load_report(BeamWorld *,BeamBytesView,BeamWorldLoadReport *);
/* Eagerly admits one exact-name application/module group in one transaction. */
BeamWorldStatus beam_world_load_batch_report(BeamWorld *,const BeamBytesView *,size_t,BeamWorldLoadReport *);
BeamWorldStatus beam_world_load_batch_report_with_policy(BeamWorld *,const BeamBytesView *,size_t,
                                                     BeamWorldOnLoadPolicy,BeamWorldLoadReport *);
BeamWorldStatus beam_world_load(BeamWorld *,BeamBytesView);
/* Cross-world names, configured while loading and before start.
 * Expose publishes one of this world's registered names to other worlds of the
 * same Engine. Bind makes `local` in this world name `exposed` in `target`:
 * send(local, Msg) copies Msg's data into a message of target's namespace and
 * delivers it to whichever process target has registered as `exposed`, or
 * raises badarg as for an unregistered name. Messages carry data only; PIDs,
 * references, funs and ports have no meaning in another world and raise badarg.
 * A binding never keeps its target alive: a stopped target behaves as an
 * unregistered name. */
BeamWorldStatus beam_world_expose(BeamWorld *,BeamBytesView name);
/* Gives the world a native library (native.h), before its module loads and
 * before start. INVALID_STATE if the module has one or is loaded already. */
BeamWorldStatus beam_world_add_natives(BeamWorld *,const BeamNativeLibrarySpec *);
BeamWorldStatus beam_world_bind(BeamWorld *,BeamBytesView local,BeamWorld *target,BeamBytesView exposed);
BeamWorldStatus beam_world_start(BeamWorld *,BeamBytesView module,BeamBytesView function,BeamBytesView input,BeamCall **);
BeamWorldStatus beam_world_call(BeamWorld *,BeamBytesView module,BeamBytesView function,BeamBytesView input,BeamCall **);
BeamWorldStatus beam_world_stop(BeamWorld *,BeamReclamation **);
/* Drop closes admission and physically drains this selected world. Pending calls
 * become cancelled; completed results survive in their own host controls. */
void beam_world_release(BeamWorld *);
/* Poll never runs BEAM. The result view is borrowed until consume/release.
 * A host-copy allocation failure can leave a ready completion unconsumed. */
BeamWorldStatus beam_call_poll(BeamCall *,BeamBytesView *);
/* Static diagnostic on an unconsumed denied completion, otherwise NULL. */
const BeamCapabilityFailure *beam_call_capability_failure(BeamCall *);
BeamWorldStatus beam_call_consume(BeamCall *);
/* Pending invocation cancellation uses causal containment, not state rollback.
 * Private families permit reuse; escaped effects require world closure. */
BeamWorldStatus beam_call_cancel(BeamCall *);
void beam_call_release(BeamCall *);
BeamWorldStatus beam_reclamation_poll(BeamReclamation *);
/* Like the polls, but block up to timeout_ns (UINT64_MAX: forever) until the
 * call settles or the world is reclaimed. A timeout returns BEAM_WORLD_PENDING.
 * They never run BEAM: a worker runs the world while the host sleeps. */
BeamWorldStatus beam_call_wait(BeamCall *,uint64_t timeout_ns,BeamBytesView *);
BeamWorldStatus beam_reclamation_wait(BeamReclamation *,uint64_t timeout_ns);
BeamWorldStatus beam_reclamation_consume(BeamReclamation *);
void beam_reclamation_release(BeamReclamation *);
#ifdef __cplusplus
}
#endif
#endif
