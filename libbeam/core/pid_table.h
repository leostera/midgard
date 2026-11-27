/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 2013-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_PID_TABLE_H
#define LIBBEAM_CORE_PID_TABLE_H
#include "alloc.h"
#include "term.h"
typedef struct BeamPidTable BeamPidTable;
typedef struct BeamCodeSpace BeamCodeSpace;
typedef struct BeamProcess BeamProcess;
typedef struct {
    BeamPidTable *owner;
    BeamProcess *process;
    Eterm id;
} BeamPidEntry;
typedef enum { BEAM_PID_OK, BEAM_PID_INVALID, BEAM_PID_NO_MEMORY, BEAM_PID_FULL, BEAM_PID_BUSY } BeamPidStatus;
/* Serialized native non-legacy PTAB free-ID ring. Entries are embedded in
 * nonmoving process allocations. Lookup borrows expire on removal/unlock.
 * PID terms, like atom terms, are namespace-relative, not owner capabilities.
 * Only terms originating in this table's world may be resolved here. */
BeamPidStatus beam_pid_table_create(BeamCodeSpace *,size_t capacity,BeamPidTable **);
BeamPidStatus beam_pid_table_destroy(BeamPidTable *);
BeamPidStatus beam_pid_insert(BeamPidTable *,BeamPidEntry *,BeamProcess *);
BeamPidStatus beam_pid_remove(BeamPidTable *,BeamPidEntry *);
BeamProcess *beam_pid_lookup(BeamPidTable *,Eterm);
int beam_pid_components(BeamPidTable *,Eterm,Uint *number,Uint *serial);
int beam_pid_from_components(BeamPidTable *,Uint number,Uint serial,Eterm *);
size_t beam_pid_count(const BeamPidTable *);
size_t beam_pid_capacity(const BeamPidTable *);
BeamPidStatus beam_pid_make_list(const BeamPidTable *,Eterm **heap,size_t count,Eterm *out);
#endif
