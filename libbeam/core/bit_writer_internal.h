/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_BIT_WRITER_INTERNAL_H
#define LIBBEAM_CORE_BIT_WRITER_INTERNAL_H
#include "bit_writer.h"
int beam_bit_writer_valid(const BeamBitWriter *);
int beam_bit_order_valid(BeamBitEndian);
/* Writer validity is a precondition. Valid declared spans, not pointer validation. */
int beam_bit_writer_overlaps_source(const BeamBitWriter *,const void *,size_t);
#endif
