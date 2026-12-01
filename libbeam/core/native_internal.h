/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * The loader's and the emulator's side of native libraries (native.h).
 */
#ifndef LIBBEAM_CORE_NATIVE_INTERNAL_H
#define LIBBEAM_CORE_NATIVE_INTERNAL_H
#include "native.h"
#include "term.h"

typedef struct BeamCodeSpace BeamCodeSpace;
typedef struct BeamProcess BeamProcess;
typedef Uint BeamInstr;
typedef struct BeamNativeLibrary BeamNativeLibrary;
typedef struct BeamNativeFunction BeamNativeFunction;

typedef enum {
    BEAM_NATIVE_OK, BEAM_NATIVE_INVALID, BEAM_NATIVE_EXISTS, BEAM_NATIVE_NO_MEMORY, BEAM_NATIVE_LIMIT
} BeamNativeResult;

/* Interns the library's names into the space and keeps it until the space is
 * destroyed. EXISTS if its module has a library or is loaded already. */
BeamNativeResult beam_code_add_natives(BeamCodeSpace *space, const BeamNativeLibrarySpec *spec);
const BeamNativeLibrary *beam_code_native_library(const BeamCodeSpace *space, Eterm module);
const BeamNativeFunction *beam_native_function(const BeamNativeLibrary *library, Eterm name, unsigned arity);
void beam_code_release_natives(BeamCodeSpace *space);

/* The entry every bound export calls through. */
Eterm beam_bif_native_call(BeamProcess *p, Eterm *args, const BeamInstr *pc);
#endif
