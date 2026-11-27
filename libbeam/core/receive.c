/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Owned timer boundary for native receive dispatch, serialized by the Engine.
 */
#define _POSIX_C_SOURCE 200809L
#include "receive.h"
#include "time_unit.h"
#include "code_internal.h"
#include "runtime_clock.h"
#include <time.h>
static BeamProcessStatus now_ns(const BeamWorld *world,uint64_t *out)
{ return beam_world_clock_ns(world,0,out)?BEAM_PROCESS_READY:BEAM_PROCESS_ENVIRONMENT; }
int beam_receive_is_infinity(BeamProcess *p,Eterm term)
{
    BeamBeamBytes name;
    return is_atom(term) && beam_atoms_name(p->entry_module->space->atoms,term,&name)==BEAM_ATOM_OK &&
           name.size==8 && !memcmp(name.data,"infinity",8);
}
BeamProcessStatus beam_receive_timer_set(BeamProcess *p,Uint milliseconds)
{
    uint64_t now;
    BeamProcessStatus status=now_ns(p->world,&now);
    if(status!=BEAM_PROCESS_READY) return status;
    if(milliseconds>(UINT64_MAX-now)/UINT64_C(1000000)) return BEAM_PROCESS_LIMIT;
    p->receive_deadline=now+milliseconds*UINT64_C(1000000);
    p->receive_timed_out=0; p->flags|=F_INSLPQUEUE; return BEAM_PROCESS_READY;
}
void beam_receive_timer_cancel(BeamProcess *p)
{
    p->flags&=~(F_INSLPQUEUE|F_TIMO);
    p->receive_timed_out=0; p->receive_deadline=0; p->receive_timeout_pc=NULL;
}
BeamProcessStatus beam_receive_timer_poll(BeamProcess *p)
{
    uint64_t now;
    if(!p->waiting || !(p->flags&F_INSLPQUEUE)) return BEAM_PROCESS_READY;
    BeamProcessStatus status=now_ns(p->world,&now);
    if(status!=BEAM_PROCESS_READY) return status;
    if(now>=p->receive_deadline) {
        if(!p->receive_timeout_pc) return BEAM_PROCESS_INVALID;
        p->receive_timed_out=1; p->receive_deadline=0;
        p->flags&=~F_INSLPQUEUE; p->flags|=F_TIMO;
        p->i=p->receive_timeout_pc; p->waiting=0;
    }
    return BEAM_PROCESS_READY;
}
