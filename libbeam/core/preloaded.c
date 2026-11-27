/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Ordinary compiler-produced pinned erlang.erl wrapper dependency.
 */
#include "code_internal.h"
#include "beam_preloaded_generated.inc"
BeamCodeStatus beam_code_preload(BeamCodeSpace *space)
{
    if(!space || space->preloading || space->modules) return BEAM_CODE_INVALID;
    BeamCodeModule *module; BeamBeamError error;
    space->preloading=1;
    BeamCodeStatus status=beam_code_load(space,beam_preloaded_erlang,sizeof(beam_preloaded_erlang),&module,&error);
    space->preloading=0;
    return status;
}
