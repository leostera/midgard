/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_WORK_BUDGET_INTERNAL_H
#define LIBBEAM_CORE_WORK_BUDGET_INTERNAL_H
#include "work_budget.h"
#include "capability.h"
struct BeamWorkBudget {
    BeamWorld *world;
    BeamAllocDomain *domain;
    struct BeamCall *call; /* borrowed pending completion; cleared before it retires */
    BeamWorkBudget *previous,*next;
    size_t references;
    uint64_t limit,remaining,denied_charge;
    int exhausted,escaped;
    const BeamCapabilityFailure *capability_failure; /* first causal denial; static storage */
};
#endif
