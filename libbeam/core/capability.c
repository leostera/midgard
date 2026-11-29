/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Explicit host policy boundary, not an implementation of prohibited effects.
 */
#include "process_internal.h"

#define BEAM_DENIAL(id, name, arity, category) \
    Eterm beam_bif_deny_##name##_##arity(BeamProcess *p,Eterm *args,const BeamInstr *pc) { \
        static const BeamCapabilityFailure failure={BEAM_CAPABILITY_##category, "erlang", #name, arity, \
            "erlang:" #name "/" #arity " denied: " #category}; \
        _Static_assert(sizeof("erlang:" #name "/" #arity " denied: " #category)<256,"bounded denial diagnostic"); \
        (void)args; (void)pc; return beam_process_deny_capability(p,&failure); \
    }
#include "capability_denials.def"
#undef BEAM_DENIAL

Eterm beam_bif_deny_uninitialized_module(BeamProcess *p,Eterm *args,const BeamInstr *pc)
{
    static const BeamCapabilityFailure failure={BEAM_CAPABILITY_NATIVE_LIBRARY,"erlang","load_nif",2,
        "erlang:load_nif/2 denied: NATIVE_LIBRARY"};
    (void)args; (void)pc;
    return beam_process_deny_capability(p,&failure);
}
Eterm beam_process_deny_capability(BeamProcess *p,const BeamCapabilityFailure *failure)
{
    assert(p && failure && failure->module && failure->function && failure->message);
    p->last_native_cost=1;
    if(!beam_work_domain_charge(p->entry_module->space->domain,1)) {
        p->status=BEAM_PROCESS_WORK_LIMIT; return THE_NON_VALUE;
    }
    p->capability_failure=failure;
    p->status=BEAM_PROCESS_CAPABILITY_DENIED;
    return THE_NON_VALUE;
}
