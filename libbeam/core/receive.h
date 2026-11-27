/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_RECEIVE_H
#define LIBBEAM_CORE_RECEIVE_H
#include "process_internal.h"
/* Engine-serialized monotonic receive timers; no callback retains actor pointers. */
int beam_receive_is_infinity(BeamProcess *,Eterm);
BeamProcessStatus beam_receive_timer_set(BeamProcess *,Uint);
void beam_receive_timer_cancel(BeamProcess *);
BeamProcessStatus beam_receive_timer_poll(BeamProcess *);
#endif
