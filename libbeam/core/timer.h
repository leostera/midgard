/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_TIMER_H
#define LIBBEAM_CORE_TIMER_H
#include "process_internal.h"
typedef struct BeamTimer BeamTimer;
Eterm beam_bif_send_after_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_start_timer_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_send_after_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_start_timer_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_cancel_timer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_cancel_timer_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_read_timer_1(BeamProcess *,Eterm *,const BeamInstr *);
void beam_timer_cancel_world(BeamWorld *);
/* Fires the world's due timers; runs on the worker that holds the world. */
void beam_timer_poll_world(BeamWorld *);
int beam_timer_world_next_deadline(const BeamWorld *,uint64_t *);
#endif
