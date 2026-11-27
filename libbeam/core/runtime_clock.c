/* SPDX-License-Identifier: Apache-2.0
 * Per-world clock boundary shared by time BIFs, receives, and timers.
 */
#define _POSIX_C_SOURCE 200809L
#include "runtime_clock.h"
#include "time_unit.h"
#include <time.h>

int beam_world_clock_ns(const BeamWorld *world,int realtime,uint64_t *out)
{
    if(!out) return 0;
    if(world && world->virtual_time) {
        uint64_t value=world->virtual_monotonic_ns;
        if(realtime) {
            if(value>UINT64_MAX-world->virtual_epoch_ns) return 0;
            value+=world->virtual_epoch_ns;
        }
        *out=value;
        return 1;
    }
    struct timespec now;
    clockid_t clock=realtime?CLOCK_REALTIME:CLOCK_MONOTONIC;
    if(clock_gettime(clock,&now) || now.tv_sec<0 || now.tv_nsec<0 ||
       (uint64_t)now.tv_nsec>=BEAM_NATIVE_TIME_UNITS_PER_SECOND ||
       (uint64_t)now.tv_sec>(UINT64_MAX-(uint64_t)now.tv_nsec)/BEAM_NATIVE_TIME_UNITS_PER_SECOND) return 0;
    *out=(uint64_t)now.tv_sec*BEAM_NATIVE_TIME_UNITS_PER_SECOND+(uint64_t)now.tv_nsec;
    return 1;
}
