/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_LINK_H
#define LIBBEAM_CORE_LINK_H
#include "beam_process.h"
typedef struct BeamLink BeamLink;
typedef struct BeamLinkHalf BeamLinkHalf;
/* Caller establishes absence of this pair before preparation (a fresh spawned
 * target has no links). Publication requires distinct live namespace identities
 * and cannot allocate, fail or execute the child. */
BeamProcessStatus beam_link_prepare(BeamProcess *,BeamLink **);
void beam_link_publish(BeamLink *,BeamProcess *);
void beam_link_discard(BeamLink *);
void beam_link_exit(BeamProcess *,int notify);
BeamProcessStatus beam_link_count(BeamProcess *,BeamProcess *,size_t *);
/* Caller reserved/precharged all list storage. No allocation or collection. */
Eterm beam_link_list(BeamProcess *,Eterm **);
#endif
