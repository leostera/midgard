/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_ALIAS_H
#define LIBBEAM_CORE_ALIAS_H
#include "beam_process.h"
typedef struct BeamAlias {
    struct BeamAlias *next;
    BeamCodeSpace *space;
    BeamProcess *owner; /* borrowed while space is open; inactive after process exit */
    uint32_t reference[3];
    int active,reply;
} BeamAlias;
BeamAlias *beam_alias_lookup(BeamCodeSpace *,Eterm,Uint *work);
void beam_alias_deactivate_process(BeamProcess *);
void beam_alias_deactivate(BeamAlias *);
Eterm beam_bif_alias_0(BeamProcess *,Eterm *,const Uint *);
Eterm beam_bif_alias_1(BeamProcess *,Eterm *,const Uint *);
Eterm beam_bif_unalias_1(BeamProcess *,Eterm *,const Uint *);
void beam_alias_space_destroy(BeamCodeSpace *);
#endif
