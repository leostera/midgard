/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Explicit-owner adaptations of beam_load.h, emu/load.h, code_ix.h, export.h.
 */
#ifndef LIBBEAM_CORE_CODE_INTERNAL_H
#define LIBBEAM_CORE_CODE_INTERNAL_H
#include "code.h"
#include "engine_internal.h"
#include "beam_program_internal.h"
#include "beam_select.h"
#include "beam_atoms_generated.h"
#include "beam_bif_ids_generated.h"
#include <stdlib.h>
#define ASSERT assert
#define MAX_ARG 255
#define CP_SIZE 1
#define S_RESERVED 4
#define TE_OK 0
#define TE_FAIL (-1)
#define TE_SHORT_WINDOW (-2)
#define TE_UNSUPPORTED (-3)
#define TE_NO_MEMORY (-4)
#define TE_BAD_FORMAT (-5)
#define IS_SSMALL(v) ((Sint)(v)>=MIN_SMALL && (Sint)(v)<=MAX_SMALL)
#define make_loader_x_reg(r) (((Uint)(r)<<_TAG_IMMED1_SIZE)|_TAG_IMMED1_PID)
#define make_loader_y_reg(r) (((Uint)(r)<<_TAG_IMMED1_SIZE)|_TAG_IMMED1_PORT)
#define loader_tag(t) ((t)&_TAG_IMMED1_MASK)
#define LOADER_X_REG _TAG_IMMED1_PID
#define LOADER_Y_REG _TAG_IMMED1_PORT
#define loader_x_reg_index(t) ((t)>>_TAG_IMMED1_SIZE)
#define loader_y_reg_index(t) ((t)>>_TAG_IMMED1_SIZE)
typedef BeamBeamOp BeamOp;
typedef BeamBeamArg BeamOpArg;
typedef struct { Eterm module, function; Uint arity; } BeamMFA;
typedef struct { BeamInstr op; void *breakpoint; BeamMFA mfa; } BeamCodeInfo;
/* Native entry breakpoint payload; tracing is unavailable in this profile,
 * so only the original opcode is needed when dispatching a patched entry. */
typedef struct { BeamInstr orig_instr; } BeamGenericBreakpoint;
typedef struct { const BeamInstr *addresses[3]; } BeamDispatchable;
typedef struct BeamExport {
    BeamDispatchable dispatch;
    int bif_number, is_bif_traced;
    Eterm lambda;
    BeamCodeInfo info;
    struct { BeamInstr op, address; } trampoline;
    BeamCodeModule *owner;
    struct BeamExport *next;
} Export;
typedef struct {
    Export export;
    BeamInstr module, function, arity, op;
} BeamMissingImport;
typedef struct { Eterm module, function; Uint arity; } BeamFile_ImportEntry;
typedef struct { size_t pos; Sint offset; unsigned packed; } LabelPatch;
typedef struct { size_t value, count, capacity; int looprec_targeted; LabelPatch *patches; } Label;
typedef struct BeamPatch { size_t pos,pc; struct BeamPatch *next; } BeamPatch;
/* A fun in a literal that the instruction at pc reads, at any depth. */
typedef struct BeamLiteralFunUse {
    size_t pc;
    const struct BeamFunEntry *entry;
    const Export *external;
} BeamLiteralFunUse;
typedef struct BeamStringPatch { size_t pos,bytes; struct BeamStringPatch *next; } BeamStringPatch;
typedef struct BeamPidTable BeamPidTable;
typedef struct BeamRegistry BeamRegistry;
struct BeamCodeSpace {
    BeamEngine *engine;
    BeamAllocDomain *domain; /* borrowed Engine allocation substrate */
    BeamAtomTable *atoms;
    Eterm node_name; /* Unnamed, non-distributed namespace; no rename/distribution API. */
    BeamPidTable *pids; /* lazy identity directory; retained empty to prevent ID reuse */
    int preloading; /* internal protected-module bootstrap only */
    BeamRegistry *registry; /* removed on logical process exit, never a moving root */
    struct BeamAlias *aliases; /* stable namespace-owned capability handles */
    BeamCodeModule *modules;
    BeamRecordModuleResolver record_resolver;
    void *record_resolver_context;
    Export *exports;
    Export natives[BEAM_NATIVE_COUNT];
    BifEntry lists_reverse_bif;
    Export apply_export; /* erlang:apply/3 is an instruction, not a value BIF */
    Export apply_fun_export; /* erlang:apply/2 dispatches a retained fun */
    size_t messages; /* owned prepared/queued fragments pin atoms and namespace */
    /* References never leave a namespace, so each one numbers its own; that
     * keeps them free of locks and independent of other Isolates' activity. */
    uint64_t reference_counter;
    struct BeamNativeLibrary *native_libraries; /* the host's, by module (native.h) */
    int loading,has_fun_literals;
};
/* The native export whose entry is `pc`, or NULL. Every native's entry is its
 * own trampoline inside `natives`, so this is a range check and one division
 * instead of a scan: it runs on every jump, call and return. */
static inline const Export *beam_native_at(const BeamCodeSpace *space,const BeamInstr *pc)
{
    uintptr_t base=(uintptr_t)space->natives,at=(uintptr_t)pc;
    if(at<base || at>=base+sizeof(space->natives)) return NULL;
    const Export *native=&space->natives[(at-base)/sizeof(Export)];
    return native->dispatch.addresses[0]==pc?native:NULL;
}
struct BeamFunEntry;
/* A NIF module either stays unavailable (its NIF is denied) or is bound to a
 * native library its Isolate's host added (native.h). */
typedef enum { BEAM_MODULE_ACTIVE, BEAM_MODULE_ON_LOAD_DENIED_NIF, BEAM_MODULE_NATIVE } BeamModuleActivation;
struct BeamCodeModule {
    BeamCodeSpace *space;
    BeamBeamProgram *program;
    BeamCodeModule *next;
    Eterm name;
    BeamInstr *words;
    size_t word_count, function_count, users, importers, pending_importers;
    Export *exports;
    size_t export_count;
    Export **imports;
    BeamCodeModule **dependencies;
    size_t import_count, external_fun_count, dependency_count;
    unsigned char md5[16];
    struct BeamFunEntry *funs;
    size_t fun_count;
    const BeamLiteralFunUse *literal_fun_uses; /* In pc order. */
    size_t literal_fun_use_count;
    Eterm attributes, compile;
    int published;
    BeamModuleActivation activation;
};
struct BeamCodeEntry { BeamCodeModule *module; Export *entry; };
typedef struct LoaderState_ {
    BeamBeamProgram *program;
    BeamCodeModule *module_code;
    BeamCodeSpace *space;
    struct { struct { size_t count; BeamFile_ImportEntry *entries; } imports; } beam;
    const BifEntry **bif_imports;
    Sint *lambda_literals;
    BeamOp *genop, *free_ops;
    Label *labels;
    size_t label_count;
    BeamInstr *codev;
    size_t ci, capacity, function_number, last_func_start, last_label,emitting_pc;
    int specific_op;
    Eterm module, function;
    unsigned arity;
    BeamPatch *literal_patches, *import_patches, *lambda_patches;
    BeamStringPatch *string_patches;
    BeamCodeStatus status;
} LoaderState;
static inline void beam_release(BeamAllocDomain *d,void *p) { if(p && beam_alloc_domain_release(d,p)!=BEAM_ALLOC_OK) abort(); }
BeamOp *beam_load_new_op(LoaderState *);
void beam_load_free_op(LoaderState *,BeamOp *);
Export *beam_export_find(BeamCodeSpace *,Eterm,Eterm,unsigned);
int beam_transform(LoaderState *);
BeamCodeStatus beam_emit(LoaderState *,BeamOp *);
BeamCodeStatus beam_finish_emit(LoaderState *);
BeamCodeStatus beam_compile_code(BeamCodeModule *);
BeamCodeStatus beam_code_prepare_module(BeamCodeModule *,LoaderState *);
BeamCodeStatus beam_code_resolve_imports(LoaderState *,BeamCodeModule *const *,size_t);
BeamCodeStatus beam_code_compile_prepared(LoaderState *);
int beam_code_module_ready(const BeamCodeModule *);
BeamCodeStatus beam_code_space_create_in_domain(BeamEngine *,BeamAllocDomain *,BeamCodeSpace **);
BeamCodeStatus beam_verify_program(LoaderState *);
int beam_instruction_supported(unsigned);
Eterm beam_bif_floor_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_ceil_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_trunc_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_round_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_float_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_tuple_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_tuple_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_make_tuple_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_error_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_exit_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_nif_error_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_re_import_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_re_version_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_re_run_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_match_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_split_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_lists_reverse_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_maps_from_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_maps_merge_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_map_next_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_get_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_get_keys_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_get_keys_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_get_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_put_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_erase_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_erase_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_system_info_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_builtin_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_memory_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_memory_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_statistics_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bump_reductions_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_alive_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_get_cookie_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_localtime_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_timestamp_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_universaltime_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_localtime_to_universaltime_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_localtime_to_universaltime_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_universaltime_to_localtime_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_posixtime_to_universaltime_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_universaltime_to_posixtime_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_monotonic_time_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_monotonic_time_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_system_time_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_system_time_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_time_offset_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_time_offset_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_send_after_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_start_timer_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_send_after_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_start_timer_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_cancel_timer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_cancel_timer_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_alias_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_alias_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_unalias_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_read_timer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_node_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_node_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_nodes_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_nodes_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_nodes_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_deny_uninitialized_module(BeamProcess *,Eterm *,const BeamInstr *);
#define BEAM_DENIAL(id, name, arity, category) Eterm beam_bif_deny_##name##_##arity(BeamProcess *,Eterm *,const BeamInstr *);
#include "capability_denials.def"
#undef BEAM_DENIAL
Eterm beam_bif_loaded_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_pre_loaded_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_module_loaded_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_load_module_2(BeamProcess *,Eterm *,const BeamInstr *);
#define BEAM_TYPE_PREDICATE(name, predicate) Eterm beam_bif_##name##_1(BeamProcess *,Eterm *,const BeamInstr *);
#include "type_predicates.def"
#undef BEAM_TYPE_PREDICATE
Eterm beam_bif_tuple_size_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_term_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_external_size_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_term_to_binary_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_term_to_binary_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_process_alive_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_process_flag_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_process_info_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_processes_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_ports_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_processes_iterator_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_processes_next_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_process_info_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_function_exported_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_module_info_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_module_info_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_mixed_plus(BeamProcess *,Eterm,Eterm);
Eterm beam_mixed_times(BeamProcess *,Eterm,Eterm);
Eterm beam_bif_times_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_convert_time_unit_3(BeamProcess *,Eterm *,const BeamInstr *);
int beam_int_div_rem(BeamProcess *,Eterm,Eterm,Eterm *,Eterm *);
Eterm beam_bif_div_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_intdiv_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_rem_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_abs_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_unary_minus(BeamProcess *,Eterm);
Eterm beam_bif_minus_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_plus_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_plus_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_minus_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bsr_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_band_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bsl_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_integer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_integer_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_integer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_integer_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_float_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_float_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_atom_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_existing_atom_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_atom_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_existing_atom_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_plusplus_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_atom_to_binary_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_atom_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_existing_atom_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_atom_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_atom_to_binary_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_integer_to_binary_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_integer_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_integer_to_list_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bor_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bxor_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bnot_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_float_to_binary_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_float_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_float_to_list_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_minusminus_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_split_binary_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_seqeq_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_sneqeq_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_element_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_hd_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_tl_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_length_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_sge_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_sgt_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_sle_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_slt_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_seq_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_sneq_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_map_get_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_map_key_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_map_size_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_raise_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_max_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_min_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_integer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_integer_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_record_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_record_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_not_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_and_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_or_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_xor_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_atom_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_is_binary_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_setelement_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_insert_element_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_integer_to_binary_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_send_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_yield_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_port_info_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_port_info_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_send_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_self_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_pid_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_pid_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_ref_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_ref_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_port_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_port_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_phash_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_phash2_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_phash2_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_group_leader_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_group_leader_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_garbage_collect_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_garbage_collect_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_make_ref_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_unique_integer_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_unique_integer_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_request_5(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_request_abandon_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_port_get_data_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_match_spec_test_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_dt_spread_tag_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_dt_restore_tag_1(BeamProcess *,Eterm *,const BeamInstr *);
BeamCodeStatus beam_code_preload(BeamCodeSpace *);
Eterm beam_bif_error_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_error_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_register_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_registered_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_whereis_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_unregister_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_opt_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_opt_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_opt_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_opt_5(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_hibernate_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_hibernate_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_monitor_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_monitor_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_monitor_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_link_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_link_4(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_spawn_link_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_monitor_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_demonitor_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_monitor_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_demonitor_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_exit_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_link_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_unlink_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_process_flag_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_iolist_to_binary_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_iolist_to_iovec_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_bitstring_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_list_to_binary_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_md5_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_md5_init_0(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_md5_update_2(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_md5_final_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_decode_packet_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_iolist_size_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bitstring_to_list_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_to_list_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_byte_size_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_bit_size_1(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_binary_part_3(BeamProcess *,Eterm *,const BeamInstr *);
Eterm beam_bif_throw_1(BeamProcess *,Eterm *,const BeamInstr *);
#endif
