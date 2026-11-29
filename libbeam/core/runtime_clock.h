/* SPDX-License-Identifier: Apache-2.0
 * Per-world clock boundary shared by time BIFs, receives, and timers.
 */
#ifndef LIBBEAM_CORE_RUNTIME_CLOCK_H
#define LIBBEAM_CORE_RUNTIME_CLOCK_H
#include "world_internal.h"
int beam_world_clock_ns(const BeamWorld *,int realtime,uint64_t *);
#endif
