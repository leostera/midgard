/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_PROCESS_INTERNAL_H
#define LIBBEAM_CORE_PROCESS_INTERNAL_H
#include "beam_process.h"
#include "exception.h"
#include "code_internal.h"
#include "decimal.h"
#include "binary_vheap.h"
#include "pid_table.h"
#include "fun.h"
#include "message.h"
#include "registry.h"
#include "receive_marker.h"
#include "monitor.h"
#include "link.h"
#include "work_budget.h"
#include "process_dict.h"
#include "capability.h"
#define F_TRAP_EXIT (1u<<0)
#define F_INSLPQUEUE (1u<<1)
#define F_TIMO (1u<<2)
#define F_DELAY_GC (1u<<13) /* pinned native matching/schedule-out flag */
typedef struct BeamCatchFrame {
    struct BeamCatchFrame *previous;
    size_t stack_offset,y_offset;
    const BeamInstr *failure_pc;
    Uint saved_freason;
} BeamCatchFrame;
struct BeamProcess {
    BeamCodeModule *entry_module;
    BeamCodeModule *pc_module; /* cached immutable code range in this namespace */
    const BeamInstr *pc_native; /* cached immutable native dispatch entry */
    BeamWorld *world; /* borrowed C task owner; task retirement precedes world destruction */
    BeamWorkBudget *work_birth,*work_active,*work_previous; /* owned stable metadata leases */
    BeamMessage *work_candidate; /* borrowed queue node, never a moving term */
    BeamPidEntry identity; /* stable allocation, never a moving-heap pointer */
    BeamMonitorNode *monitors_origin,*monitors_target;
    BeamLinkHalf *links; /* symmetric metadata, detached before either process dies */
    Uint bitdata; /* native matching accumulator survives host-budget safepoints */
    BeamMessage *exit_signal; /* owned first terminal signal, including sender-causal credit */
    BeamRegisteredProcess *registered; /* borrowed association owned by code space */
    BeamFunLease *fun_leases; /* one lease per defining module, represented by a stable entry */
    BeamMessageQueue messages; /* native inner queue; immutable fragments own their code/offheap roots */
    int waiting; /* serialized scheduler state, not a terminal result */
    int hibernating; /* restart at the prepared MFA on the first subsequent message */
    int yield_requested; /* dynamic erlang:yield/0 returns before cooperative schedule-out */
    Uint flags;
    Uint save_calls;
    Sint fcalls;
    int receive_timed_out;
    uint64_t receive_deadline;
    const BeamInstr *receive_timeout_pc;
    BeamMessage *receive_message; /* borrowed selected node; cleared before unlink/advance */
    Eterm receive_root; /* actor-owned matching view; registered even across scheduler yields */
    const BeamMFA *current;
    BeamMFA local_mfa; /* owned copy of a private function's native word header */
    const BeamInstr *i;
    const BeamInstr *record_retry_pc; /* owned module PC during one ensure-loaded retry */
    Eterm reg[MAX_REG];
    double float_regs[MAX_REG]; /* BEAM fr registers, preserved across cooperative yields */
    Eterm *heap, *htop, *stop, *hend;
    BeamOffHeap off_heap, writable;
    uint64_t bin_vheap_sz; /* owned soft collection threshold, in words */
    BeamProcDict *dictionary; /* independent owned metadata; data[] are moving roots */
    Eterm error_handler; /* atom-only process setting; defaults independently on spawn */
    Eterm group_leader; /* local PID; NIL until a root's own identity is observed */
    Eterm construction_root; /* explicit temporary root during fallible append */
    Eterm native_time_root; /* intermediate native time term across unit conversion GC */
    Eterm caught_trace; /* last owned exception trace exposed to compiled helpers */
    BeamDecimal *decimal; /* sole pending native continuation; independent scratch */
    Uint freason; /* Native encoded scalar, never a GC root. */
    Eterm fvalue,exception_value; /* Pending payload and expanded terminal value. */
    Eterm ftrace; /* Owned opaque supplied trace; moving root, never a raw code pointer. */
    const BeamInstr *native_callsite,*native_trace_previous; /* owned code leases, not heap aliases */
    Uint arity, last_gc_cost, last_native_cost;
    Uint length_saved_arity; /* precise register-root extent across resumable i_length */
    int length_arity_active;
    size_t collections, heap_reserved;
    uint64_t reductions_total, reductions_last_query;
    size_t last_binary_bytes; /* zero/copy work reported by one storage operation */
    BeamProcessStatus status;
    BeamCatchFrame *catch_frames; /* owned LIFO unwind targets; offsets survive moving GC */
    const BeamCapabilityFailure *capability_failure; /* static diagnostic, not a term */
    int running;
};
BeamProcessStatus beam_process_identity(BeamProcess *,Eterm *);
BeamProcessStatus beam_process_group_leader(BeamProcess *,Eterm *);
/* Charge before denial; failure must bypass guest handlers and guards. */
Eterm beam_process_deny_capability(BeamProcess *,const BeamCapabilityFailure *);
/* Prepare an unpublished local-fun/0 child with copied environment and PID.
 * Domain/namespace serialization is required; queue publication is separate. */
BeamProcessStatus beam_process_create_fun(BeamProcess *,Eterm,size_t,BeamProcess **);
/* Parsed MFA start: namespace atoms and a proper list of exactly arity terms.
 * The caller keeps arguments rooted; preparation never collects its heap. */
typedef struct BeamSpawnMfa { Eterm module,function,arguments; unsigned arity; } BeamSpawnMfa;
BeamProcessStatus beam_process_create_mfa(BeamProcess *,const BeamSpawnMfa *,size_t,BeamProcess **);
int beam_process_collect_live(BeamProcess *,size_t,size_t);
int beam_heap_reserve(BeamProcess *,size_t,size_t);
int beam_heap_reserve_binary(BeamProcess *,size_t need,size_t incoming_bytes,size_t live);
/* Conservative native-term alias check, including dead allocated heap objects.
 * Unknown object families abort rather than silently hiding possible roots. */
int beam_process_has_other_reference(const BeamProcess *,Eterm,const Eterm *except);
int beam_flat_size(BeamAllocDomain *,Eterm,size_t *);
/* Fallible only on binary reference/overhead exhaustion after size/reserve.
 * Failure rolls back the new offheap prefix and heap top, never shared source.
 * For fun-containing terms the caller must first retain every defining entry
 * in the destination process with beam_fun_retain. This primitive copies term
 * storage only; it neither acquires nor transfers code leases. */
Eterm beam_copy_flat(Eterm,Eterm **,BeamOffHeap *);
extern const BeamInstr beam_host_return[1];
#endif
