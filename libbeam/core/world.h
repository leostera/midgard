/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_WORLD_H
#define LIBBEAM_CORE_WORLD_H
#include "engine.h"
#include "load_report.h"
#include "capability.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct LbWorld LbWorld;
typedef struct LbCall LbCall;
typedef struct LbReclamation LbReclamation;
typedef enum { LB_WORLD_ON_LOAD_REJECT, LB_WORLD_ON_LOAD_DEFER_DENIED_NIF } LbWorldOnLoadPolicy;
typedef enum {
    LB_WORLD_OK, LB_WORLD_PENDING, LB_WORLD_INVALID, LB_WORLD_INVALID_STATE,
    LB_WORLD_CLOSED, LB_WORLD_FULL, LB_WORLD_LIMIT, LB_WORLD_NO_MEMORY,
    LB_WORLD_BAD_BEAM, LB_WORLD_UNSUPPORTED, LB_WORLD_NOT_FOUND,
    LB_WORLD_EXCEPTION, LB_WORLD_CANCELLED, LB_WORLD_BAD_RESULT,
    LB_WORLD_RESOURCE_LIMIT, LB_WORLD_EXECUTION_REFUSED, LB_WORLD_ENVIRONMENT,
    LB_WORLD_MEMORY_LIMIT, LB_WORLD_WORK_LIMIT, LB_WORLD_CAPABILITY_DENIED
} LbWorldStatus;
typedef struct { const unsigned char *data; size_t size; } LbBytesView;
#define LB_CALL_BYTES_LIMIT (64u * 1024u)
#define LB_CALL_COUNT_LIMIT 64u
#define LB_CALL_QUEUE_LIMIT (1024u * 1024u)

/* Serialized host control. Actual guest execution occurs only on the Engine
 * worker. Opaque handles retain finite control state, not reclaimed VM storage. */
typedef struct { LbResourceLimits limits; size_t current,peak; int closed; } LbWorldResourceUsage;
LbWorldStatus lb_world_create_with_overrides(LbEngine *,const LbResourceOverrides *,LbWorld **);
LbWorldStatus lb_world_create(LbEngine *,LbWorld **);
/* Virtual time is opt-in per world. Advance is monotonic and wakes the serialized worker. */
LbWorldStatus lb_world_advance_time(LbWorld *,uint64_t milliseconds);
/* Read-only accounting also works on a retained closed control. */
LbWorldStatus lb_world_resource_usage(LbWorld *,LbWorldResourceUsage *);
/* Diagnostic stage points only to static runtime metadata, never guest/arena
 * storage. Offset is an import-table index for "unresolved import", otherwise
 * the loader's byte/instruction location. It remains valid after rollback. */
typedef LbLoadReport LbWorldLoadReport;
LbWorldStatus lb_world_load_report(LbWorld *,LbBytesView,LbWorldLoadReport *);
/* Eagerly admits one exact-name application/module group in one transaction. */
LbWorldStatus lb_world_load_batch_report(LbWorld *,const LbBytesView *,size_t,LbWorldLoadReport *);
LbWorldStatus lb_world_load_batch_report_with_policy(LbWorld *,const LbBytesView *,size_t,
                                                     LbWorldOnLoadPolicy,LbWorldLoadReport *);
LbWorldStatus lb_world_load(LbWorld *,LbBytesView);
/* Cross-world names, configured while loading and before start.
 * Expose publishes one of this world's registered names to other worlds of the
 * same Engine. Bind makes `local` in this world name `exposed` in `target`:
 * send(local, Msg) copies Msg's data into a message of target's namespace and
 * delivers it to whichever process target has registered as `exposed`, or
 * raises badarg as for an unregistered name. Messages carry data only; PIDs,
 * references, funs and ports have no meaning in another world and raise badarg.
 * A binding never keeps its target alive: a stopped target behaves as an
 * unregistered name. */
LbWorldStatus lb_world_expose(LbWorld *,LbBytesView name);
LbWorldStatus lb_world_bind(LbWorld *,LbBytesView local,LbWorld *target,LbBytesView exposed);
LbWorldStatus lb_world_start(LbWorld *,LbBytesView module,LbBytesView function,LbBytesView input,LbCall **);
LbWorldStatus lb_world_call(LbWorld *,LbBytesView module,LbBytesView function,LbBytesView input,LbCall **);
LbWorldStatus lb_world_stop(LbWorld *,LbReclamation **);
/* Drop closes admission and physically drains this selected world. Pending calls
 * become cancelled; completed results survive in their own host controls. */
void lb_world_release(LbWorld *);
/* Poll never runs BEAM. The result view is borrowed until consume/release.
 * A host-copy allocation failure can leave a ready completion unconsumed. */
LbWorldStatus lb_call_poll(LbCall *,LbBytesView *);
/* Static diagnostic on an unconsumed denied completion, otherwise NULL. */
const LbCapabilityFailure *lb_call_capability_failure(LbCall *);
LbWorldStatus lb_call_consume(LbCall *);
/* Pending invocation cancellation uses causal containment, not state rollback.
 * Private families permit reuse; escaped effects require world closure. */
LbWorldStatus lb_call_cancel(LbCall *);
void lb_call_release(LbCall *);
LbWorldStatus lb_reclamation_poll(LbReclamation *);
LbWorldStatus lb_reclamation_consume(LbReclamation *);
void lb_reclamation_release(LbReclamation *);
#ifdef __cplusplus
}
#endif
#endif
