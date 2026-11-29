/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_ALLOC_INTERNAL_H
#define LIBBEAM_CORE_ALLOC_INTERNAL_H
#include "alloc.h"
typedef union BeamBlock BeamBlock;
typedef struct BeamWorkBudget BeamWorkBudget;
/* Stable C metadata, embedded in a world's host control. Child backing is not
 * simultaneously charged to the shared Engine. Parent callback lifetime is
 * retained until the embedded child and every allocation have been released. */
struct BeamAllocDomain {
    BeamSystemAllocator system;
    BeamBlock *blocks;
    BeamAllocDomain *parent;
    size_t children,current,peak,limit;
    size_t block_count; /* exact live registry length, including allocation headers */
    BeamAllocStatus failure;
    BeamWorkBudget *work; /* borrowed only within the serialized operation's owned lease */
    /* First denied owner stays leased until cleanup; later quota/OOM results
     * cannot overwrite causal failure attribution. */
    BeamWorkBudget *failed_work;
};
/* Fresh zeroed storage only. A child is destroyed before its containing control.
 * Init performs no callback/allocation; destroy refuses live allocations/users. */
BeamAllocStatus beam_alloc_scope_init(BeamAllocDomain *parent,BeamAllocDomain *storage,size_t limit);
/* Trusted internal release for exact live pointers returned by this domain. */
BeamAllocStatus beam_alloc_domain_release_owned(BeamAllocDomain *,void *);
#endif
