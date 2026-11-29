/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_EXIT_SIGNAL_H
#define LIBBEAM_CORE_EXIT_SIGNAL_H
#include "beam_process.h"
typedef enum { BEAM_EXIT_EXPLICIT, BEAM_EXIT_LINK } BeamExitSignalKind;
/* Engine-serialized delivery. from is an identity, not a liveness assertion.
 * All storage and causal credit are acquired before receiver mutation. */
BeamProcessStatus beam_exit_signal_send(BeamProcess *,BeamProcess *,Eterm from,Eterm reason,BeamExitSignalKind);
/* Consume the first terminal signal at an interpreter safepoint. Its immutable
 * fragment owns both reason/code roots and the sender's causal budget. */
BeamProcessStatus beam_exit_signal_receive(BeamProcess *);
#endif
