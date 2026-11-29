/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Owned register.c name/Process association boundary.
 */
#ifndef LIBBEAM_CORE_REGISTRY_H
#define LIBBEAM_CORE_REGISTRY_H
#include "beam_process.h"
typedef struct BeamRegistry BeamRegistry;
typedef struct BeamRegisteredProcess BeamRegisteredProcess;
BeamProcess *beam_registry_lookup(BeamCodeSpace *,Eterm,Uint *cost);
BeamProcessStatus beam_registry_register(BeamProcess *,Eterm,Eterm);
BeamProcessStatus beam_registry_names(BeamProcess *,Eterm *);
void beam_registry_remove(BeamProcess *);
#endif
