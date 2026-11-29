/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Heap-compatible native-record layout, matching the field positions in
 * OTP's ErtsRecordDefinition and ErtsRecordInstance.
 */
#ifndef LIBBEAM_CORE_NATIVE_RECORD_H
#define LIBBEAM_CORE_NATIVE_RECORD_H
#include "term.h"
#include "beam_program_internal.h"
#include "process_internal.h"
typedef struct {
    Eterm thing_word, field_order, hash, module, name, is_exported;
    Eterm keys[];
} BeamRecordTermDefinition;
typedef struct {
    Eterm thing_word, record_definition;
    Eterm values[];
} BeamRecordTermInstance;
static inline BeamRecordTermInstance *beam_record_instance(Eterm term)
{
    return is_record(term)?(BeamRecordTermInstance *)record_val(term):NULL;
}
static inline size_t beam_record_term_field_count(Eterm term)
{
    return ((size_t)(beam_record_instance(term)->thing_word>>_HEADER_ARITY_OFFS))-1;
}
static inline BeamRecordTermDefinition *beam_record_term_definition(Eterm term)
{
    BeamRecordTermInstance *instance=beam_record_instance(term);
    if(!instance || !is_tuple(instance->record_definition)) return NULL;
    return (BeamRecordTermDefinition *)tuple_val(instance->record_definition);
}
/* Updates are emitted pairs of atom keys and source terms; the latter are
 * resolved only after a possible GC has refreshed the process registers. */
Eterm beam_record_create(BeamProcess *,const BeamRecordDefinition *,Eterm module,
                       size_t live,size_t update_words,const BeamInstr *updates);
Eterm beam_record_update(BeamProcess *,Eterm source,size_t live,
                       size_t update_words,const BeamInstr *updates);
Eterm beam_record_get_field(BeamProcess *,Eterm source,Eterm id,Eterm key,int local);
#endif
