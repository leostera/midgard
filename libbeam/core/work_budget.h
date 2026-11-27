/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_WORK_BUDGET_H
#define LIBBEAM_CORE_WORK_BUDGET_H
#include "alloc.h"
#include <stdint.h>
typedef struct BeamWorld BeamWorld;
typedef struct BeamWorkBudget BeamWorkBudget;
typedef struct BeamProcess BeamProcess;
struct BeamMessage;
typedef struct { BeamWorkBudget *birth,*active; } BeamWorkProcessLease;
typedef struct {
    uint64_t limit,remaining,denied_charge;
    int exhausted,escaped;
} BeamWorkUsage;
/* Serialized, stable owned metadata; never a moving term/PID capability.
 * Creation uses the resolved world policy, not a newly replenished world counter.
 * Each task/message/call lease must be retained before its effect is published. */
BeamWorkBudget *beam_work_budget_create(BeamWorld *);
/* The other independently admitted source of credit: one message delivered from
 * another world, charged like a new invocation of the receiving world. */
BeamWorkBudget *beam_work_budget_create_delivery(BeamWorld *);
BeamAllocStatus beam_work_budget_retain(BeamWorkBudget *);
void beam_work_budget_release(BeamWorkBudget *);
/* NULL denotes an explicitly unmetered component/management operation, not a
 * permitted production invocation. Zero cost never resets an existing owner. */
int beam_work_budget_charge(BeamWorkBudget *,uint64_t);
void beam_work_budget_escape(BeamWorkBudget *);
BeamWorkUsage beam_work_budget_usage(const BeamWorkBudget *);
uint64_t beam_work_bulk_units(uint64_t); /* ceil(bytes or words / 16), no overflow */
/* Prepare leases before PID/runnable publication; publishing is infallible.
 * Abort consumes any prepared prefix. Process teardown consumes published leases. */
BeamAllocStatus beam_work_process_prepare(BeamWorkBudget *,BeamWorkProcessLease *);
void beam_work_process_abort(BeamWorkProcessLease *);
void beam_work_process_publish(BeamProcess *,BeamWorkProcessLease *);
void beam_work_process_release(BeamProcess *);
void beam_work_domain_borrow(BeamAllocDomain *,BeamWorkBudget *);
BeamWorkBudget *beam_work_domain_owner(const BeamAllocDomain *);
int beam_work_domain_charge(BeamAllocDomain *,uint64_t);
void beam_work_domain_clear_failure(BeamAllocDomain *);
int beam_work_receive_begin(BeamProcess *,struct BeamMessage *);
void beam_work_receive_end(BeamProcess *,int consumed);
void beam_work_cross_effect(BeamWorkBudget *,BeamWorkBudget *);
#endif
