/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_ALLOC_H
#define LIBBEAM_CORE_ALLOC_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Internal, serialized owned backing/accounting primitive; not a guest term
 * format, Engine, GC, or concurrent API. Callback/context lifetime includes domain
 * destruction. Allocations must have malloc-equivalent alignment; callbacks
 * must not reenter the domain. A NULL allocator selects malloc/free.
 */
typedef struct {
    void *context;
    void *(*allocate)(void *context, size_t size);
    void (*release)(void *context, void *allocation);
} BeamSystemAllocator;
typedef struct BeamAllocDomain BeamAllocDomain;
typedef enum {
    BEAM_ALLOC_OK,
    BEAM_ALLOC_INVALID,
    BEAM_ALLOC_NO_MEMORY,
    BEAM_ALLOC_BUSY,
    BEAM_ALLOC_LIMIT,
    BEAM_ALLOC_WORK_LIMIT
} BeamAllocStatus;
typedef struct { size_t current,peak,limit; } BeamAllocUsage;
/* Serialized allocation-operation diagnostics. Callers clear the causal result
 * before an outer operation; quota denial and callback OOM remain distinct. */
BeamAllocUsage beam_alloc_domain_usage(const BeamAllocDomain *);
void beam_alloc_domain_begin_operation(BeamAllocDomain *);
BeamAllocStatus beam_alloc_domain_failure(const BeamAllocDomain *);

/* Valid output pointers are set to NULL on failure. Zero-size allocation is
 * invalid. Allocation results are max_align_t-aligned, not initialized.
 */
BeamAllocStatus beam_alloc_domain_create(const BeamSystemAllocator *, BeamAllocDomain **);
BeamAllocStatus beam_alloc_domain_allocate(BeamAllocDomain *, size_t, void **);
/* Exact live allocation from this domain only. Does not dereference an unknown
 * input pointer. This is ownership checking, not protection against stale-pointer
 * address reuse; callers must obey allocation lifetimes.
 */
BeamAllocStatus beam_alloc_domain_release(BeamAllocDomain *, void *);
/* Refuses nonempty domains without mutation; never force-frees live users.
 * On success the domain pointer is invalid and may not be used again.
 */
BeamAllocStatus beam_alloc_domain_destroy(BeamAllocDomain *);
#ifdef __cplusplus
}
#endif
#endif
