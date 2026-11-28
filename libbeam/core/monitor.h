/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2017-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Local serialized erl_monitor_link.h monitor-data representations.
 */
#ifndef LIBBEAM_CORE_MONITOR_H
#define LIBBEAM_CORE_MONITOR_H
#include "beam_process.h"
#include "reference.h"
typedef struct BeamMonitorNode BeamMonitorNode;
struct BeamMonitorNode {
    union {
        struct { void *next,*specific; Eterm tag; Sint mlenoffs; } signal;
        struct { Uint parent; BeamMonitorNode *right,*left; } tree;
        struct { BeamMonitorNode *next,*prev; } list;
    } node;
    union { Eterm item; void *ptr; } other;
    uint16_t offset,key_offset;
    uint32_t flags;
};
typedef struct BeamMonitor {
    BeamMonitorNode origin;
    union { BeamMonitorNode target; Eterm ref_heap[BEAM_REF_WORDS]; } u;
    Eterm ref;
    uint32_t refc; /* Engine serialization replaces atomic half ownership */
    Eterm heap[BEAM_REF_WORDS];
    /* Owner pointers are borrowed only while their corresponding half links. */
    BeamProcess *origin_process,*target_process;
    Eterm target_name; /* NIL or an immutable namespace atom; never a moving root */
    Eterm down_tag; /* immediate monitor signal tag, default am_DOWN */
} BeamMonitor;
_Static_assert(sizeof(BeamMonitorNode)==6*sizeof(Eterm),"native monitor node");
BeamProcessStatus beam_monitor_prepare(BeamProcess *,Eterm,BeamMonitor **);
void beam_monitor_discard(BeamMonitor *);
void beam_monitor_publish(BeamMonitor *,BeamProcess *);
int beam_monitor_demonitor(BeamProcess *,Eterm,int flush);
void beam_monitor_exit(BeamProcess *,int notify);
#endif
