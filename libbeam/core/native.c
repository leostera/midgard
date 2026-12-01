/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Native libraries a host gives an Isolate (libbeam RFD0005); see native.h.
 */
#include "native_internal.h"
#include "code_internal.h"
#include "process_internal.h"
#include "alloc_internal.h"
#include "work_budget_internal.h"
#include "message.h"
#include <string.h>

struct BeamNativeFunction { Eterm name; unsigned arity; BeamNativeFn fn; void *context; };
struct BeamNativeLibrary {
    BeamNativeLibrary *next;
    Eterm name, module, native_error;
    size_t count;
    BeamNativeFunction functions[];
};
struct BeamNativeCall {
    const unsigned char *args;
    size_t args_size;
    BeamAllocDomain *domain;
    unsigned char *answer;
    size_t answer_size;
    BeamNativeStatus status;
    int answered, failed;
};

static BeamNativeResult intern(BeamCodeSpace *space, const char *name, Eterm *out)
{
    size_t size = name ? strlen(name) : 0;
    if (!size) return BEAM_NATIVE_INVALID;
    switch (beam_atoms_intern(space->atoms, name, size, out)) {
    case BEAM_ATOM_OK: return BEAM_NATIVE_OK;
    case BEAM_ATOM_NO_MEMORY: return BEAM_NATIVE_NO_MEMORY;
    case BEAM_ATOM_LIMIT: return BEAM_NATIVE_LIMIT;
    default: return BEAM_NATIVE_INVALID;
    }
}

const BeamNativeLibrary *beam_code_native_library(const BeamCodeSpace *space, Eterm module)
{
    for (const BeamNativeLibrary *library = space ? space->native_libraries : NULL; library; library = library->next)
        if (library->module == module) return library;
    return NULL;
}

const BeamNativeFunction *beam_native_function(const BeamNativeLibrary *library, Eterm name, unsigned arity)
{
    for (size_t i = 0; library && i < library->count; ++i)
        if (library->functions[i].name == name && library->functions[i].arity == arity) return &library->functions[i];
    return NULL;
}

BeamNativeResult beam_code_add_natives(BeamCodeSpace *space, const BeamNativeLibrarySpec *spec)
{
    if (!space || !spec || !spec->functions || !spec->count || spec->count > 1024) return BEAM_NATIVE_INVALID;
    for (size_t i = 0; i < spec->count; ++i)
        if (!spec->functions[i].fn || spec->functions[i].arity > MAX_ARG) return BEAM_NATIVE_INVALID;
    Eterm name, module, native_error;
    BeamNativeResult result;
    if ((result = intern(space, spec->name, &name)) != BEAM_NATIVE_OK) return result;
    if ((result = intern(space, spec->module, &module)) != BEAM_NATIVE_OK) return result;
    if ((result = intern(space, "native_error", &native_error)) != BEAM_NATIVE_OK) return result;
    if (beam_code_native_library(space, module)) return BEAM_NATIVE_EXISTS;
    /* A module already loaded keeps the code it has. */
    for (BeamCodeModule *loaded = space->modules; loaded; loaded = loaded->next)
        if (loaded->name == module) return BEAM_NATIVE_EXISTS;
    void *memory;
    size_t bytes = sizeof(BeamNativeLibrary) + spec->count * sizeof(BeamNativeFunction);
    if (beam_alloc_domain_allocate(space->domain, bytes, &memory) != BEAM_ALLOC_OK) return BEAM_NATIVE_NO_MEMORY;
    BeamNativeLibrary *library = memory;
    memset(library, 0, bytes);
    library->name = name; library->module = module; library->native_error = native_error;
    library->count = spec->count;
    for (size_t i = 0; i < spec->count; ++i) {
        BeamNativeFunction *function = &library->functions[i];
        if ((result = intern(space, spec->functions[i].name, &function->name)) != BEAM_NATIVE_OK) {
            beam_release(space->domain, library);
            return result;
        }
        function->arity = spec->functions[i].arity;
        function->fn = spec->functions[i].fn;
        function->context = spec->functions[i].context;
        if (beam_native_function(library, function->name, function->arity) != function) {
            beam_release(space->domain, library);
            return BEAM_NATIVE_INVALID;
        }
    }
    library->next = space->native_libraries;
    space->native_libraries = library;
    return BEAM_NATIVE_OK;
}

void beam_code_release_natives(BeamCodeSpace *space)
{
    BeamNativeLibrary *library = space->native_libraries, *next;
    space->native_libraries = NULL;
    for (; library; library = next) {
        next = library->next;
        beam_release(space->domain, library);
    }
}

void beam_native_args(const BeamNativeCall *call, const unsigned char **bytes, size_t *size)
{
    *bytes = call->args;
    *size = call->args_size;
}

int beam_native_answer(BeamNativeCall *call, BeamNativeStatus status, const unsigned char *bytes, size_t size)
{
    if (!call || call->answered || (status != BEAM_NATIVE_RETURNED && status != BEAM_NATIVE_RAISED) ||
        !bytes || !size) return -1;
    void *memory;
    call->answered = 1;
    if (beam_alloc_domain_allocate(call->domain, size, &memory) != BEAM_ALLOC_OK) {
        call->failed = 1;
        return -1;
    }
    memcpy(memory, bytes, size);
    call->answer = memory;
    call->answer_size = size;
    call->status = status;
    return 0;
}

/* error:{native_error, F, A}: the host broke the contract. */
static Eterm native_error(BeamProcess *p, const BeamNativeLibrary *library, const BeamMFA *mfa)
{
    size_t need;
    if (!beam_size_add(4, p->heap_reserved, &need)) { p->status = BEAM_PROCESS_LIMIT; return THE_NON_VALUE; }
    if (!beam_heap_reserve(p, need, 0)) {
        BeamAllocStatus cause = beam_alloc_domain_failure(p->entry_module->space->domain);
        p->status = cause == BEAM_ALLOC_WORK_LIMIT ? BEAM_PROCESS_WORK_LIMIT :
            cause == BEAM_ALLOC_LIMIT ? BEAM_PROCESS_LIMIT : BEAM_PROCESS_NO_MEMORY;
        return THE_NON_VALUE;
    }
    Eterm *hp = p->htop;
    hp[0] = make_arityval(3); hp[1] = library->native_error; hp[2] = mfa->function; hp[3] = make_small(mfa->arity);
    p->htop += 4;
    p->fvalue = make_tuple(hp);
    p->freason = BEAM_EXC_ERROR;
    return THE_NON_VALUE;
}

Eterm beam_bif_native_call(BeamProcess *p, Eterm *args, const BeamInstr *pc)
{
    BeamCodeSpace *space = p->entry_module->space;
    const BeamMFA *mfa = p->current; /* call_bif_W's export */
    const BeamNativeLibrary *library = mfa ? beam_code_native_library(space, mfa->module) : NULL;
    const BeamNativeFunction *function = library ? beam_native_function(library, mfa->function, (unsigned)mfa->arity) : NULL;
    (void)pc;
    p->last_native_cost = 0;
    if (!function) { p->status = BEAM_PROCESS_INVALID; return THE_NON_VALUE; }

    unsigned char *bytes = NULL; size_t size = 0;
    BeamProcessStatus encoded = beam_etf_encode_list(p, args, function->arity, &bytes, &size);
    if (encoded == BEAM_PROCESS_EXCEPTION) { p->freason = BEAM_EXC_BADARG; return THE_NON_VALUE; }
    if (encoded != BEAM_PROCESS_READY) { p->status = encoded; return THE_NON_VALUE; }

    BeamNativeCall call = {bytes, size, space->domain, NULL, 0, BEAM_NATIVE_RETURNED, 0, 0};
    BeamNativeStatus status = function->fn(function->context, &call);
    if (beam_alloc_domain_release(space->domain, bytes) != BEAM_ALLOC_OK) abort();

    /* The call pays for the bytes it moved, both ways. */
    uint64_t work = 1 + beam_work_bulk_units((uint64_t)(size + call.answer_size) * 8);
    Eterm result = THE_NON_VALUE;
    if (!beam_work_domain_charge(space->domain, work)) p->status = BEAM_PROCESS_WORK_LIMIT;
    else if (call.failed) p->status = BEAM_PROCESS_NO_MEMORY;
    else if (!call.answered || call.status != status) result = native_error(p, library, mfa);
    else {
        result = beam_etf_decode_onto_heap(p, call.answer, call.answer_size);
        if (!is_non_value(result) && status == BEAM_NATIVE_RAISED) {
            p->fvalue = result;
            p->freason = BEAM_EXC_ERROR;
            result = THE_NON_VALUE;
        }
    }
    p->last_native_cost += (Uint)work;
    if (call.answer && beam_alloc_domain_release(space->domain, call.answer) != BEAM_ALLOC_OK) abort();
    return result;
}
