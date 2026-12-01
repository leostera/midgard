/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 *
 * Native libraries a host gives an Isolate (libbeam RFD0005). Guest code can't
 * load native code: a module whose on_load loads a NIF, and whose name a
 * library added to its Isolate claims, is bound at load instead. Each of its
 * exports that the library defines calls the host's function; the others
 * stay unavailable, as a denied NIF module's are. Arguments and answers cross
 * as external term format and hold only data.
 */
#ifndef LIBBEAM_CORE_NATIVE_H
#define LIBBEAM_CORE_NATIVE_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct BeamNativeCall BeamNativeCall;
typedef enum { BEAM_NATIVE_RETURNED = 0, BEAM_NATIVE_RAISED = 1 } BeamNativeStatus;
/* Runs on the thread running the Isolate. It answers exactly once, with
 * beam_native_answer, and returns the status it answered with. It must not
 * call back into libbeam or wait on anything the Isolate would have to do. */
typedef BeamNativeStatus (*BeamNativeFn)(void *context, BeamNativeCall *call);

typedef struct {
    const char *name;     /* NUL-terminated */
    unsigned arity;
    BeamNativeFn fn;
    void *context;        /* valid while the Isolate lives */
} BeamNativeFunctionSpec;
typedef struct BeamNativeLibrarySpec {
    const char *name;     /* what load_nif names */
    const char *module;   /* the one module it binds */
    const BeamNativeFunctionSpec *functions;
    size_t count;
} BeamNativeLibrarySpec;

/* For the host function: the argument list [A1, ..., An], and its answer.
 * The answer is copied; 0 on success, -1 if it answered already, the answer
 * is empty, or the copy found no memory. */
void beam_native_args(const BeamNativeCall *call, const unsigned char **bytes, size_t *size);
int beam_native_answer(BeamNativeCall *call, BeamNativeStatus status, const unsigned char *bytes, size_t size);

#ifdef __cplusplus
}
#endif
#endif
