/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 */
#ifndef LIBBEAM_CORE_MAP_RUNTIME_H
#define LIBBEAM_CORE_MAP_RUNTIME_H
#include "beam_process.h"
/* Cap map-update operands at a bounded profile size. Maps beyond the native
 * flatmap limit may be admitted only for compile-time structure and refuse at
 * execution until HAMT construction is supported. */
#define BEAM_MAP_MAX_FIELDS 256u
typedef enum {
    BEAM_MAP_OK,
    BEAM_MAP_MISSING,
    BEAM_MAP_NO_MEMORY,
    BEAM_MAP_LIMIT,
    BEAM_MAP_WORK_LIMIT,
    BEAM_MAP_UNSUPPORTED,
    BEAM_MAP_INVALID
} BeamMapStatus;
/* Reserve before reading movable operands into native scratch. The subsequent
 * constructors are allocation-free and consume only the words they publish. */
BeamMapStatus beam_map_reserve(BeamProcess *, size_t maximum_words, size_t live);
BeamMapStatus beam_map_is_map(Eterm term, int *is_map);
BeamMapStatus beam_map_reservation_words(Eterm map, size_t updates, int exact,
                                    size_t *words);
BeamMapStatus beam_map_find(BeamProcess *, Eterm map, Eterm key, Eterm *value);
/* Bounded order for loader-time flatmap validation and literal key sorting. */
BeamMapStatus beam_map_compare_literals(Eterm left, Eterm right, int *order);
BeamMapStatus beam_map_compare_keys(BeamProcess *,Eterm,Eterm,int *);
BeamMapStatus beam_map_create(BeamProcess *, const Eterm *keys, const Eterm *values,
                          size_t count, Eterm *result);
BeamMapStatus beam_map_create_literal(BeamProcess *, Eterm keys, const Eterm *values,
                                  size_t count, Eterm *result);
BeamMapStatus beam_map_update_assoc(BeamProcess *, Eterm map, const Eterm *keys,
                                const Eterm *values, size_t count, Eterm *result);
BeamMapStatus beam_map_update_exact(BeamProcess *, Eterm map, const Eterm *keys,
                                const Eterm *values, size_t count, Eterm *result);
BeamMapStatus beam_map_update_exact_missing(BeamProcess *, Eterm map, const Eterm *keys,
                                        const Eterm *values, size_t count,
                                        Eterm *result, Eterm *missing_key);
#endif
