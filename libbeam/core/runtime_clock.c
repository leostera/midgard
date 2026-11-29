/* SPDX-License-Identifier: Apache-2.0
 * Per-world clock boundary shared by time BIFs, receives, and timers.
 */
#include "runtime_clock.h"
#include "time_unit.h"
#include "platform.h"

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
    if(realtime) return beam_realtime_ns(out);
    uint64_t now=beam_monotonic_ns();
    if(now==UINT64_MAX) return 0;
    *out=now;
    return 1;
}
