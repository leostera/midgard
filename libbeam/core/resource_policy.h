/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_RESOURCE_POLICY_H
#define LIBBEAM_CORE_RESOURCE_POLICY_H
#include <stddef.h>
#include <stdint.h>
#define BEAM_DEFAULT_MEMORY_BYTES (256u * 1024u * 1024u)
#define BEAM_DEFAULT_INVOCATION_WORK UINT64_C(10000000)
typedef struct { size_t memory_bytes; uint64_t invocation_work; } BeamResourceLimits;
/* Explicit presence permits zero to be rejected, never treated as unlimited. */
typedef struct {
    int has_memory,has_work;
    size_t memory_bytes;
    uint64_t invocation_work;
    int has_virtual_time;
    uint64_t virtual_epoch_ms;
    int virtual_auto_advance;
} BeamResourceOverrides;
static inline BeamResourceLimits beam_resource_defaults(void)
{ BeamResourceLimits limits={BEAM_DEFAULT_MEMORY_BYTES,BEAM_DEFAULT_INVOCATION_WORK}; return limits; }
static inline int beam_resource_limits_valid(BeamResourceLimits limits)
{ return limits.memory_bytes!=0 && limits.invocation_work!=0; }
#endif
