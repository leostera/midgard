/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_CODE_H
#define LIBBEAM_CORE_CODE_H
#include "beam_program.h"
#include "load_report.h"
#include "engine.h"
typedef struct BeamCodeSpace BeamCodeSpace;
typedef struct BeamCodeModule BeamCodeModule;
typedef struct BeamCodeEntry BeamCodeEntry;
typedef struct { const unsigned char *data; size_t size; } BeamCodeInput;
/* The host supplies bytes for a missing record-definition module. Bytes remain
 * borrowed until the synchronous load finishes. Returning {NULL,0} means no
 * module is available; the guest then receives badrecord. */
typedef BeamCodeInput (*BeamRecordModuleResolver)(void *context, Eterm module);
#define BEAM_CODE_BATCH_MODULE_LIMIT 4096u
#define BEAM_CODE_BATCH_BYTES_LIMIT (64u * 1024u * 1024u)
typedef enum { BEAM_CODE_OK, BEAM_CODE_INVALID, BEAM_CODE_FORMAT, BEAM_CODE_UNSUPPORTED,
               BEAM_CODE_NO_MEMORY, BEAM_CODE_LIMIT, BEAM_CODE_BUSY, BEAM_CODE_NOT_FOUND,
               BEAM_CODE_EXISTS, BEAM_CODE_UNRESOLVED, BEAM_CODE_CLOSED } BeamCodeStatus;
typedef enum { BEAM_CODE_ON_LOAD_REJECT, BEAM_CODE_ON_LOAD_DEFER_DENIED_NIF } BeamCodeOnLoadPolicy;
/* Serialized C ownership boundary. No implicit OTP services or filesystem load.
 * All functions/imports must pass the single admitted interpreter profile.
 * Load is atomic, including atom identities and namespace backing. No hot reload.
 * Native effects are the explicit builtin catalog, never a name-based fallback.
 * With an asynchronous Engine worker, host raw C accesses require the Engine
 * control borrow (executor.h); this includes final space destruction. */
/* A space retains its Engine through physical destruction. */
BeamCodeStatus beam_code_space_create(BeamEngine *, BeamCodeSpace **);
BeamCodeStatus beam_code_space_destroy(BeamCodeSpace *);
BeamAtomTable *beam_code_space_atoms(BeamCodeSpace *); /* borrowed; no concurrent writer */
/* Optional, explicit host resolution for OTP external native-record creation.
 * Register before running processes; callback must not reenter this code space. */
BeamCodeStatus beam_code_space_set_record_resolver(BeamCodeSpace *, BeamRecordModuleResolver, void *context);
BeamCodeStatus beam_code_load_report(BeamCodeSpace *, const void *, size_t, BeamCodeModule **, BeamBeamError *, BeamLoadReport *);
BeamCodeStatus beam_code_load(BeamCodeSpace *, const void *, size_t, BeamCodeModule **, BeamBeamError *);
/* At most 4096 modules and 64 MiB aggregate encoded input per group. Atom
 * identities and all code exports become visible in one no-fail commit. Inputs
 * are copied into the world-owned preparation arena. Dependencies may
 * refer forward or form cycles within this exact-name batch. */
BeamCodeStatus beam_code_load_batch(BeamCodeSpace *, const BeamCodeInput *, size_t, BeamBeamError *, BeamLoadReport *);
BeamCodeStatus beam_code_load_batch_with_policy(BeamCodeSpace *, const BeamCodeInput *, size_t,
                                            BeamCodeOnLoadPolicy, BeamBeamError *, BeamLoadReport *);
BeamCodeStatus beam_code_unload(BeamCodeModule *); /* refuses frames/entries/importers */
/* Whole-space retirement handles mutually importing module groups atomically. */
BeamCodeStatus beam_code_unload_all(BeamCodeSpace *);
BeamCodeStatus beam_code_entry_acquire(BeamCodeSpace *, Eterm module, Eterm function, unsigned arity, BeamCodeEntry **);
void beam_code_entry_release(BeamCodeEntry *);
/* Entry views retain the actual module, not a successfully allocated empty token. */
const Uint *beam_code_entry_address(const BeamCodeEntry *);
const Uint *beam_code_module_words(const BeamCodeModule *, size_t *);
Eterm beam_code_module_name(const BeamCodeModule *);
size_t beam_code_module_function_count(const BeamCodeModule *);
#endif
