/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_CAPABILITY_H
#define LIBBEAM_CORE_CAPABILITY_H
/* Only explicitly reviewed unavailable capabilities use this outcome. Unknown
 * imports/instructions and ordinary missing implementations remain refusals. */
typedef enum {
    BEAM_CAPABILITY_CODE_LOADING,
    BEAM_CAPABILITY_NATIVE_LIBRARY,
    BEAM_CAPABILITY_HOST_OUTPUT,
    BEAM_CAPABILITY_HOST_CONTROL,
    BEAM_CAPABILITY_HOST_PORT,
    BEAM_CAPABILITY_DISTRIBUTION
} BeamCapability;
/* Descriptors and all strings have static storage duration. Never point into
 * guest atoms, heaps, code arenas or arguments. This survives World teardown
 * without allocation, interning, GC roots or code leases. */
typedef struct {
    BeamCapability capability;
    const char *module,*function;
    unsigned arity;
    const char *message; /* bounded compile-time MFA/capability diagnostic */
} BeamCapabilityFailure;
#endif
