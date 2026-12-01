/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Reversible C ownership for the actual interpreter/native-dispatch substrate.
 * No OTP startup, process table, ethread library, tenant TLS or singleton.
 * A joinable worker is started lazily by actual asynchronous task admission.
 */
#define _XOPEN_SOURCE 700
#ifdef __APPLE__
#define _DARWIN_C_SOURCE /* _SC_NPROCESSORS_ONLN */
#endif
#include "code_internal.h"
#include "executor.h"
#include "fun.h"

static void release_catalog(BeamEngine *engine)
{
    beam_executor_shutdown(engine);
    beam_release(engine->domain,(void *)engine->bifs);
    engine->bifs=NULL;
    beam_numeric_locale_destroy(&engine->numeric_locale);
    engine->closed=1;
}
static void release_control(BeamEngine *engine)
{
    BeamAllocDomain *domain=engine->domain;
    assert(!engine->owner_live && !__atomic_load_n(&engine->spaces,__ATOMIC_ACQUIRE) && !engine->tasks && !engine->worlds);
    release_catalog(engine);
    beam_release(domain,engine);
    if(beam_alloc_domain_destroy(domain)!=BEAM_ALLOC_OK) abort();
}
static unsigned default_workers(const BeamSystemAllocator *allocator)
{
    /* A custom allocator need not be thread-safe, so it gets one worker. */
    if(allocator) return 1;
    unsigned online=beam_cpu_count();
    return online>256?256:online;
}
BeamEngineStatus beam_engine_create_with_limits(const BeamSystemAllocator *allocator,const BeamResourceLimits *limits,BeamEngine **out)
{ return beam_engine_create_with_options(allocator,limits,NULL,out); }
BeamEngineStatus beam_engine_create_with_options(const BeamSystemAllocator *allocator,const BeamResourceLimits *limits,
                                             const BeamEngineOptions *options,BeamEngine **out)
{
    BeamAllocDomain *domain=NULL;
    BeamEngine *engine;
    BifEntry *catalog;
    void *memory;
    BeamAllocStatus status;
    const struct { unsigned id; BifEntry entry; } natives[]={
        {BIF_universaltime_0,{am_erlang,am_universaltime,0,beam_bif_universaltime_0,BIF_KIND_HEAVY}},
        {BIF_get_module_info_1,{am_erlang,am_get_module_info,1,beam_bif_module_info_1,BIF_KIND_HEAVY}},
        {BIF_get_module_info_2,{am_erlang,am_get_module_info,2,beam_bif_module_info_2,BIF_KIND_HEAVY}},
        {BIF_splus_2,{am_erlang,am_Plus,2,beam_bif_plus_2,BIF_KIND_HEAVY}},
        {BIF_integer_to_binary_1,{am_erlang,am_integer_to_binary,1,beam_bif_integer_to_binary_1,BIF_KIND_HEAVY}},
        {BIF_send_2,{am_erlang,am_send,2,beam_bif_send_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+41u,{am_erlang,am_send,3,beam_bif_send_3,BIF_KIND_HEAVY}},
        {BIF_SIZE+42u,{am_erlang,am_yield,0,beam_bif_yield_0,BIF_KIND_HEAVY}},
        {BIF_SIZE+43u,{am_erlang,am_port_info,1,beam_bif_port_info_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+44u,{am_erlang,am_port_info,2,beam_bif_port_info_2,BIF_KIND_HEAVY}},
        {BIF_port_get_data_1,{am_erlang,am_port_get_data,1,beam_bif_port_get_data_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+45u,{am_erlang,am_memory,0,beam_bif_memory_0,BIF_KIND_HEAVY}},
        {BIF_SIZE+46u,{am_erlang,am_memory,1,beam_bif_memory_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+47u,{am_erlang,am_statistics,1,beam_bif_statistics_1,BIF_KIND_HEAVY}},
        {BIF_bump_reductions_1,{am_erlang,am_bump_reductions,1,beam_bif_bump_reductions_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+48u,{am_erlang,am_localtime_to_universaltime,1,beam_bif_localtime_to_universaltime_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+49u,{am_erlang,am_localtime_to_universaltime,2,beam_bif_localtime_to_universaltime_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+50u,{am_erlang,am_universaltime_to_localtime,1,beam_bif_universaltime_to_localtime_1,BIF_KIND_HEAVY}},
        {BIF_posixtime_to_universaltime_1,{am_erlang,am_posixtime_to_universaltime,1,beam_bif_posixtime_to_universaltime_1,BIF_KIND_HEAVY}},
        {BIF_universaltime_to_posixtime_1,{am_erlang,am_universaltime_to_posixtime,1,beam_bif_universaltime_to_posixtime_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+51u,{am_erlang,am_spawn_request,5,beam_bif_spawn_request_5,BIF_KIND_HEAVY}},
        {BIF_SIZE+52u,{am_erlang,am_processes_iterator,0,beam_bif_processes_iterator_0,BIF_KIND_HEAVY}},
        {BIF_SIZE+53u,{am_erlang,am_processes_next,1,beam_bif_processes_next_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+54u,{am_erlang,am_hibernate,0,beam_bif_hibernate_0,BIF_KIND_HEAVY}},
        {BIF_spawn_request_abandon_1,{am_erlang,am_spawn_request_abandon,1,beam_bif_spawn_request_abandon_1,BIF_KIND_HEAVY}},
        {BIF_match_spec_test_3,{am_erlang,am_match_spec_test,3,beam_bif_match_spec_test_3,BIF_KIND_HEAVY}},
        {BIF_dt_spread_tag_1,{am_erlang,am_dt_spread_tag,1,beam_bif_dt_spread_tag_1,BIF_KIND_HEAVY}},
        {BIF_dt_restore_tag_1,{am_erlang,am_dt_restore_tag,1,beam_bif_dt_restore_tag_1,BIF_KIND_HEAVY}},
        {BIF_is_builtin_3,{am_erlang,am_is_builtin,3,beam_bif_is_builtin_3,BIF_KIND_HEAVY}},
        {BIF_self_0,{am_erlang,am_self,0,beam_bif_self_0,BIF_KIND_HEAVY}},
        {BIF_pid_to_list_1,{am_erlang,am_pid_to_list,1,beam_bif_pid_to_list_1,BIF_KIND_HEAVY}},
        {BIF_list_to_pid_1,{am_erlang,am_list_to_pid,1,beam_bif_list_to_pid_1,BIF_KIND_HEAVY}},
        {BIF_ref_to_list_1,{am_erlang,am_ref_to_list,1,beam_bif_ref_to_list_1,BIF_KIND_HEAVY}},
        {BIF_list_to_ref_1,{am_erlang,am_list_to_ref,1,beam_bif_list_to_ref_1,BIF_KIND_HEAVY}},
        {BIF_port_to_list_1,{am_erlang,am_port_to_list,1,beam_bif_port_to_list_1,BIF_KIND_HEAVY}},
        {BIF_list_to_port_1,{am_erlang,am_list_to_port,1,beam_bif_list_to_port_1,BIF_KIND_HEAVY}},
        {BIF_phash_2,{am_erlang,am_phash,2,beam_bif_phash_2,BIF_KIND_HEAVY}},
        {BIF_phash2_1,{am_erlang,am_phash2,1,beam_bif_phash2_1,BIF_KIND_HEAVY}},
        {BIF_phash2_2,{am_erlang,am_phash2,2,beam_bif_phash2_2,BIF_KIND_HEAVY}},
        {BIF_group_leader_0,{am_erlang,am_group_leader,0,beam_bif_group_leader_0,BIF_KIND_HEAVY}},
        {BIF_SIZE+21u,{am_erlang,am_group_leader,2,beam_bif_group_leader_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+22u,{am_erlang,am_spawn_monitor,3,beam_bif_spawn_monitor_3,BIF_KIND_HEAVY}},
        {BIF_SIZE+19u,{am_erlang,am_garbage_collect,0,beam_bif_garbage_collect_0,BIF_KIND_HEAVY}},
        {BIF_SIZE+20u,{am_erlang,am_garbage_collect,1,beam_bif_garbage_collect_1,BIF_KIND_HEAVY}},
        {BIF_node_0,{am_erlang,am_node,0,beam_bif_node_0,BIF_KIND_HEAVY}},
        {BIF_node_1,{am_erlang,am_node,1,beam_bif_node_1,BIF_KIND_GUARD}},
        {BIF_nodes_0,{am_erlang,am_nodes,0,beam_bif_nodes_0,BIF_KIND_HEAVY}},
        {BIF_nodes_1,{am_erlang,am_nodes,1,beam_bif_nodes_1,BIF_KIND_HEAVY}},
        {BIF_nodes_2,{am_erlang,am_nodes,2,beam_bif_nodes_2,BIF_KIND_HEAVY}},
        {BIF_ports_0,{am_erlang,am_ports,0,beam_bif_ports_0,BIF_KIND_HEAVY}},
        {BIF_make_ref_0,{am_erlang,am_make_ref,0,beam_bif_make_ref_0,BIF_KIND_HEAVY}},
        {BIF_unique_integer_0,{am_erlang,am_unique_integer,0,beam_bif_unique_integer_0,BIF_KIND_HEAVY}},
        {BIF_unique_integer_1,{am_erlang,am_unique_integer,1,beam_bif_unique_integer_1,BIF_KIND_HEAVY}},
        {BIF_is_function_1,{am_erlang,am_is_function,1,beam_bif_is_function_1,BIF_KIND_GUARD}},
        {BIF_is_function_2,{am_erlang,am_is_function,2,beam_bif_is_function_2,BIF_KIND_GUARD}},
        {BIF_fun_info_2,{am_erlang,am_fun_info,2,beam_bif_fun_info_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+28u,{am_erlang,am_fun_info,1,beam_bif_fun_info_1,BIF_KIND_HEAVY}},
        {BIF_make_fun_3,{am_erlang,am_make_fun,3,beam_bif_make_fun_3,BIF_KIND_HEAVY}},
        {BIF_fun_info_mfa_1,{am_erlang,am_fun_info_mfa,1,beam_bif_fun_info_mfa_1,BIF_KIND_HEAVY}},
        {BIF_fun_to_list_1,{am_erlang,am_fun_to_list,1,beam_bif_fun_to_list_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+32u,{am_erlang,am_spawn,2,beam_bif_spawn_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+34u,{am_erlang,am_spawn,4,beam_bif_spawn_4,BIF_KIND_HEAVY}},
        {BIF_SIZE+35u,{am_erlang,am_spawn_opt,5,beam_bif_spawn_opt_5,BIF_KIND_HEAVY}},
        {BIF_SIZE+36u,{am_erlang,am_spawn_link,2,beam_bif_spawn_link_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+37u,{am_erlang,am_spawn_link,4,beam_bif_spawn_link_4,BIF_KIND_HEAVY}},
        {BIF_SIZE+38u,{am_erlang,am_spawn_monitor,2,beam_bif_spawn_monitor_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+39u,{am_erlang,am_spawn_monitor,4,beam_bif_spawn_monitor_4,BIF_KIND_HEAVY}},
        {BIF_SIZE+33u,{am_erlang,am_spawn_opt,3,beam_bif_spawn_opt_3,BIF_KIND_HEAVY}},
        {BIF_spawn_3,{am_erlang,am_spawn,3,beam_bif_spawn_3,BIF_KIND_HEAVY}},
        {BIF_error_1,{am_erlang,am_error,1,beam_bif_error_1,BIF_KIND_HEAVY}},
        {BIF_exit_1,{am_erlang,am_exit,1,beam_bif_exit_1,BIF_KIND_HEAVY}},
        {BIF_nif_error_1,{am_erlang,am_nif_error,1,beam_bif_nif_error_1,BIF_KIND_HEAVY}},
        {BIF_register_2,{am_erlang,am_register,2,beam_bif_register_2,BIF_KIND_HEAVY}},
        {BIF_registered_0,{am_erlang,am_registered,0,beam_bif_registered_0,BIF_KIND_HEAVY}},
        {BIF_whereis_1,{am_erlang,am_whereis,1,beam_bif_whereis_1,BIF_KIND_HEAVY}},
        {BIF_unregister_1,{am_erlang,am_unregister,1,beam_bif_unregister_1,BIF_KIND_HEAVY}},
        {BIF_error_3,{am_erlang,am_error,3,beam_bif_error_3,BIF_KIND_HEAVY}},
        {BIF_SIZE+25u,{am_erlang,am_spawn_opt,2,beam_bif_spawn_opt_2,BIF_KIND_HEAVY}},
        {BIF_spawn_opt_4,{am_erlang,am_spawn_opt,4,beam_bif_spawn_opt_4,BIF_KIND_HEAVY}},
        {BIF_monitor_2,{am_erlang,am_monitor,2,beam_bif_monitor_2,BIF_KIND_HEAVY}},
        {BIF_monitor_3,{am_erlang,am_monitor,3,beam_bif_monitor_3,BIF_KIND_HEAVY}},
        {BIF_demonitor_1,{am_erlang,am_demonitor,1,beam_bif_demonitor_1,BIF_KIND_HEAVY}},
        {BIF_demonitor_2,{am_erlang,am_demonitor,2,beam_bif_demonitor_2,BIF_KIND_HEAVY}},
        {BIF_exit_2,{am_erlang,am_exit,2,beam_bif_exit_2,BIF_KIND_HEAVY}},
        {BIF_link_1,{am_erlang,am_link,1,beam_bif_link_1,BIF_KIND_HEAVY}},
        {BIF_spawn_link_3,{am_erlang,am_spawn_link,3,beam_bif_spawn_link_3,BIF_KIND_HEAVY}},
        {BIF_unlink_1,{am_erlang,am_unlink,1,beam_bif_unlink_1,BIF_KIND_HEAVY}},
        {BIF_process_flag_2,{am_erlang,am_process_flag,2,beam_bif_process_flag_2,BIF_KIND_HEAVY}},
        {BIF_iolist_to_binary_1,{am_erlang,am_iolist_to_binary,1,beam_bif_iolist_to_binary_1,BIF_KIND_HEAVY}},
        {BIF_iolist_to_iovec_1,{am_erlang,am_iolist_to_iovec,1,beam_bif_iolist_to_iovec_1,BIF_KIND_HEAVY}},
        {BIF_list_to_bitstring_1,{am_erlang,am_list_to_bitstring,1,beam_bif_list_to_bitstring_1,BIF_KIND_HEAVY}},
        {BIF_list_to_binary_1,{am_erlang,am_list_to_binary,1,beam_bif_list_to_binary_1,BIF_KIND_HEAVY}},
        {BIF_md5_1,{am_erlang,am_md5,1,beam_bif_md5_1,BIF_KIND_HEAVY}},
        {BIF_md5_init_0,{am_erlang,am_md5_init,0,beam_bif_md5_init_0,BIF_KIND_HEAVY}},
        {BIF_md5_update_2,{am_erlang,am_md5_update,2,beam_bif_md5_update_2,BIF_KIND_HEAVY}},
        {BIF_md5_final_1,{am_erlang,am_md5_final,1,beam_bif_md5_final_1,BIF_KIND_HEAVY}},
        {BIF_decode_packet_3,{am_erlang,am_decode_packet,3,beam_bif_decode_packet_3,BIF_KIND_HEAVY}},
        {BIF_iolist_size_1,{am_erlang,am_iolist_size,1,beam_bif_iolist_size_1,BIF_KIND_HEAVY}},
        {BIF_binary_to_list_1,{am_erlang,am_binary_to_list,1,beam_bif_binary_to_list_1,BIF_KIND_HEAVY}},
        {BIF_bitstring_to_list_1,{am_erlang,am_bitstring_to_list,1,beam_bif_bitstring_to_list_1,BIF_KIND_HEAVY}},
        {BIF_binary_to_list_3,{am_erlang,am_binary_to_list,3,beam_bif_binary_to_list_3,BIF_KIND_HEAVY}},
        {BIF_byte_size_1,{am_erlang,am_byte_size,1,beam_bif_byte_size_1,BIF_KIND_GUARD}},
        {BIF_bit_size_1,{am_erlang,am_bit_size,1,beam_bif_bit_size_1,BIF_KIND_GUARD}},
        {BIF_throw_1,{am_erlang,am_throw,1,beam_bif_throw_1,BIF_KIND_HEAVY}},
        {BIF_sminus_2,{am_erlang,am_Minus,2,beam_bif_minus_2,BIF_KIND_HEAVY}},
        {BIF_binary_part_3,{am_erlang,am_binary_part,3,beam_bif_binary_part_3,BIF_KIND_HEAVY}},
        {BIF_bsr_2,{am_erlang,am_bsr,2,beam_bif_bsr_2,BIF_KIND_HEAVY}},
        {BIF_band_2,{am_erlang,am_band,2,beam_bif_band_2,BIF_KIND_HEAVY}},
        {BIF_bsl_2,{am_erlang,am_bsl,2,beam_bif_bsl_2,BIF_KIND_HEAVY}},
        /* erlang:binary_to_integer/1 is an ordinary preloaded wrapper in OTP,
         * but its bounded integer conversion is native here under that exact MFA. */
        {BIF_SIZE,{am_erlang,am_binary_to_integer,1,beam_bif_binary_to_integer_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+23u,{am_erlang,am_binary_to_integer,2,beam_bif_binary_to_integer_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+24u,{am_erlang,am_convert_time_unit,3,beam_bif_convert_time_unit_3,BIF_KIND_HEAVY}},
        {BIF_system_info_1,{am_erlang,am_system_info,1,beam_bif_system_info_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+29u,{am_erlang,am_is_alive,0,beam_bif_is_alive_0,BIF_KIND_HEAVY}},
        {BIF_SIZE+31u,{am_erlang,am_get_cookie,0,beam_bif_get_cookie_0,BIF_KIND_HEAVY}},
        {BIF_localtime_0,{am_erlang,am_localtime,0,beam_bif_localtime_0,BIF_KIND_HEAVY}},
        {BIF_timestamp_0,{am_erlang,am_timestamp,0,beam_bif_timestamp_0,BIF_KIND_HEAVY}},
        {BIF_monotonic_time_0,{am_erlang,am_monotonic_time,0,beam_bif_monotonic_time_0,BIF_KIND_HEAVY}},
        {BIF_monotonic_time_1,{am_erlang,am_monotonic_time,1,beam_bif_monotonic_time_1,BIF_KIND_HEAVY}},
        {BIF_system_time_0,{am_erlang,am_system_time,0,beam_bif_system_time_0,BIF_KIND_HEAVY}},
        {BIF_system_time_1,{am_erlang,am_system_time,1,beam_bif_system_time_1,BIF_KIND_HEAVY}},
        {BIF_time_offset_0,{am_erlang,am_time_offset,0,beam_bif_time_offset_0,BIF_KIND_HEAVY}},
        {BIF_time_offset_1,{am_erlang,am_time_offset,1,beam_bif_time_offset_1,BIF_KIND_HEAVY}},
        {BIF_send_after_3,{am_erlang,am_send_after,3,beam_bif_send_after_3,BIF_KIND_HEAVY}},
        {BIF_start_timer_3,{am_erlang,am_start_timer,3,beam_bif_start_timer_3,BIF_KIND_HEAVY}},
        {BIF_send_after_4,{am_erlang,am_send_after,4,beam_bif_send_after_4,BIF_KIND_HEAVY}},
        {BIF_start_timer_4,{am_erlang,am_start_timer,4,beam_bif_start_timer_4,BIF_KIND_HEAVY}},
        {BIF_cancel_timer_1,{am_erlang,am_cancel_timer,1,beam_bif_cancel_timer_1,BIF_KIND_HEAVY}},
        {BIF_cancel_timer_2,{am_erlang,am_cancel_timer,2,beam_bif_cancel_timer_2,BIF_KIND_HEAVY}},
        {BIF_read_timer_1,{am_erlang,am_read_timer,1,beam_bif_read_timer_1,BIF_KIND_HEAVY}},
        {BIF_alias_1,{am_erlang,am_alias,1,beam_bif_alias_1,BIF_KIND_HEAVY}},
        {BIF_unalias_1,{am_erlang,am_unalias,1,beam_bif_unalias_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+26u,{am_erlang,am_alias,0,beam_bif_alias_0,BIF_KIND_HEAVY}},
        {BIF_binary_to_float_1,{am_erlang,am_binary_to_float,1,beam_bif_binary_to_float_1,BIF_KIND_HEAVY}},
        {BIF_list_to_float_1,{am_erlang,am_list_to_float,1,beam_bif_list_to_float_1,BIF_KIND_HEAVY}},
        {BIF_binary_to_atom_2,{am_erlang,am_binary_to_atom,2,beam_bif_binary_to_atom_2,BIF_KIND_HEAVY}},
        {BIF_binary_to_existing_atom_2,{am_erlang,am_binary_to_existing_atom,2,beam_bif_binary_to_existing_atom_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+1u,{am_erlang,am_binary_to_atom,1,beam_bif_binary_to_atom_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+2u,{am_erlang,am_binary_to_existing_atom,1,beam_bif_binary_to_existing_atom_1,BIF_KIND_HEAVY}},
        {BIF_ebif_plusplus_2,{am_erlang,am_PlusPlus,2,beam_bif_plusplus_2,BIF_KIND_HEAVY}},
        {BIF_atom_to_binary_2,{am_erlang,am_atom_to_binary,2,beam_bif_atom_to_binary_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+3u,{am_erlang,am_atom_to_binary,1,beam_bif_atom_to_binary_1,BIF_KIND_HEAVY}},
        {BIF_integer_to_binary_2,{am_erlang,am_integer_to_binary,2,beam_bif_integer_to_binary_2,BIF_KIND_HEAVY}},
        {BIF_integer_to_list_1,{am_erlang,am_integer_to_list,1,beam_bif_integer_to_list_1,BIF_KIND_HEAVY}},
        {BIF_integer_to_list_2,{am_erlang,am_integer_to_list,2,beam_bif_integer_to_list_2,BIF_KIND_HEAVY}},
        {BIF_bor_2,{am_erlang,am_bor,2,beam_bif_bor_2,BIF_KIND_HEAVY}},
        {BIF_bxor_2,{am_erlang,am_bxor,2,beam_bif_bxor_2,BIF_KIND_HEAVY}},
        {BIF_bnot_1,{am_erlang,am_bnot,1,beam_bif_bnot_1,BIF_KIND_HEAVY}},
        {BIF_float_to_binary_2,{am_erlang,am_float_to_binary,2,beam_bif_float_to_binary_2,BIF_KIND_HEAVY}},
        {BIF_float_to_list_1,{am_erlang,am_float_to_list,1,beam_bif_float_to_list_1,BIF_KIND_HEAVY}},
        {BIF_float_to_list_2,{am_erlang,am_float_to_list,2,beam_bif_float_to_list_2,BIF_KIND_HEAVY}},
        {BIF_ebif_minusminus_2,{am_erlang,am_MinusMinus,2,beam_bif_minusminus_2,BIF_KIND_HEAVY}},
        {BIF_split_binary_2,{am_erlang,am_split_binary,2,beam_bif_split_binary_2,BIF_KIND_HEAVY}},
        {BIF_seq_2,{am_erlang,am_Eq,2,beam_bif_seq_2,BIF_KIND_GUARD}},
        {BIF_sneq_2,{am_erlang,am_Neq,2,beam_bif_sneq_2,BIF_KIND_GUARD}},
        {BIF_element_2,{am_erlang,am_element,2,beam_bif_element_2,BIF_KIND_GUARD}},
        {BIF_length_1,{am_erlang,am_length,1,beam_bif_length_1,BIF_KIND_GUARD}},
        {BIF_sge_2,{am_erlang,am_Ge,2,beam_bif_sge_2,BIF_KIND_GUARD}},
        {BIF_sgt_2,{am_erlang,am_Gt,2,beam_bif_sgt_2,BIF_KIND_GUARD}},
        {BIF_sle_2,{am_erlang,am_Le,2,beam_bif_sle_2,BIF_KIND_GUARD}},
        {BIF_slt_2,{am_erlang,am_Lt,2,beam_bif_slt_2,BIF_KIND_GUARD}},
        {BIF_seqeq_2,{am_erlang,am_Eqeq,2,beam_bif_seqeq_2,BIF_KIND_GUARD}},
        {BIF_sneqeq_2,{am_erlang,am_Neqeq,2,beam_bif_sneqeq_2,BIF_KIND_GUARD}},
        {BIF_map_get_2,{am_erlang,am_map_get,2,beam_bif_map_get_2,BIF_KIND_GUARD}},
        {BIF_raise_3,{am_erlang,am_raise,3,beam_bif_raise_3,BIF_KIND_HEAVY}},
        {BIF_max_2,{am_erlang,am_max,2,beam_bif_max_2,BIF_KIND_GUARD}},
        {BIF_setelement_3,{am_erlang,am_setelement,3,beam_bif_setelement_3,BIF_KIND_HEAVY}},
        {BIF_insert_element_3,{am_erlang,am_insert_element,3,beam_bif_insert_element_3,BIF_KIND_HEAVY}},
        {BIF_stimes_2,{am_erlang,am_Times,2,beam_bif_times_2,BIF_KIND_HEAVY}},
        {BIF_div_2,{am_erlang,am_Div,2,beam_bif_div_2,BIF_KIND_HEAVY}},
        {BIF_intdiv_2,{am_erlang,am_div,2,beam_bif_intdiv_2,BIF_KIND_HEAVY}},
        {BIF_abs_1,{am_erlang,am_abs,1,beam_bif_abs_1,BIF_KIND_HEAVY}},
        {BIF_sminus_1,{am_erlang,am_Minus,1,beam_bif_minus_1,BIF_KIND_HEAVY}},
        {BIF_splus_1,{am_erlang,am_Plus,1,beam_bif_plus_1,BIF_KIND_GUARD}},
        {BIF_rem_2,{am_erlang,am_rem,2,beam_bif_rem_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+4u,{am_erlang,am_list_to_integer,1,beam_bif_list_to_integer_1,BIF_KIND_HEAVY}},
        {BIF_erts_internal_list_to_integer_2,{am_erts_internal,am_list_to_integer,2,beam_bif_list_to_integer_2,BIF_KIND_HEAVY}},
        {BIF_SIZE+27u,{am_erlang,am_list_to_integer,2,beam_bif_list_to_integer_2,BIF_KIND_HEAVY}},
        {BIF_min_2,{am_erlang,am_min,2,beam_bif_min_2,BIF_KIND_GUARD}},
        {BIF_is_map_key_2,{am_erlang,am_is_map_key,2,beam_bif_is_map_key_2,BIF_KIND_GUARD}},
        {BIF_map_size_1,{am_erlang,am_map_size,1,beam_bif_map_size_1,BIF_KIND_GUARD}},
        {BIF_is_integer_1,{am_erlang,am_is_integer,1,beam_bif_is_integer_1,BIF_KIND_GUARD}},
        {BIF_is_integer_3,{am_erlang,am_is_integer,3,beam_bif_is_integer_3,BIF_KIND_GUARD}},
        {BIF_is_record_2,{am_erlang,am_is_record,2,beam_bif_is_record_2,BIF_KIND_GUARD}},
        {BIF_is_record_3,{am_erlang,am_is_record,3,beam_bif_is_record_3,BIF_KIND_GUARD}},
        {BIF_hd_1,{am_erlang,am_hd,1,beam_bif_hd_1,BIF_KIND_GUARD}},
        {BIF_tl_1,{am_erlang,am_tl,1,beam_bif_tl_1,BIF_KIND_GUARD}},
        {BIF_is_list_1,{am_erlang,am_is_list,1,beam_bif_is_list_1,BIF_KIND_GUARD}},
        {BIF_not_1,{am_erlang,am_not,1,beam_bif_not_1,BIF_KIND_GUARD}},
        {BIF_and_2,{am_erlang,am_and,2,beam_bif_and_2,BIF_KIND_GUARD}},
        {BIF_or_2,{am_erlang,am_or,2,beam_bif_or_2,BIF_KIND_GUARD}},
        {BIF_xor_2,{am_erlang,am_xor,2,beam_bif_xor_2,BIF_KIND_GUARD}},
        {BIF_is_atom_1,{am_erlang,am_is_atom,1,beam_bif_is_atom_1,BIF_KIND_GUARD}},
        {BIF_list_to_atom_1,{am_erlang,am_list_to_atom,1,beam_bif_list_to_atom_1,BIF_KIND_HEAVY}},
        {BIF_list_to_existing_atom_1,{am_erlang,am_list_to_existing_atom,1,beam_bif_list_to_existing_atom_1,BIF_KIND_HEAVY}},
        {BIF_atom_to_list_1,{am_erlang,am_atom_to_list,1,beam_bif_atom_to_list_1,BIF_KIND_HEAVY}},
        {BIF_is_binary_1,{am_erlang,am_is_binary,1,beam_bif_is_binary_1,BIF_KIND_GUARD}},
        {BIF_function_exported_3,{am_erlang,am_function_exported,3,beam_bif_function_exported_3,BIF_KIND_HEAVY}},
        {BIF_process_info_1,{am_erlang,am_process_info,1,beam_bif_process_info_1,BIF_KIND_HEAVY}},
        {BIF_processes_0,{am_erlang,am_processes,0,beam_bif_processes_0,BIF_KIND_HEAVY}},
        {BIF_process_info_2,{am_erlang,am_process_info,2,beam_bif_process_info_2,BIF_KIND_HEAVY}},
        {BIF_is_process_alive_1,{am_erlang,am_is_process_alive,1,beam_bif_is_process_alive_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+40u,{am_erlang,am_process_flag,3,beam_bif_process_flag_3,BIF_KIND_HEAVY}},
        {BIF_binary_to_term_1,{am_erlang,am_binary_to_term,1,beam_bif_binary_to_term_1,BIF_KIND_HEAVY}},
        {BIF_external_size_1,{am_erlang,am_external_size,1,beam_bif_external_size_1,BIF_KIND_HEAVY}},
        {BIF_term_to_binary_1,{am_erlang,am_term_to_binary,1,beam_bif_term_to_binary_1,BIF_KIND_HEAVY}},
        {BIF_term_to_binary_2,{am_erlang,am_term_to_binary,2,beam_bif_term_to_binary_2,BIF_KIND_HEAVY}},
        {BIF_loaded_0,{am_erlang,am_loaded,0,beam_bif_loaded_0,BIF_KIND_HEAVY}},
        {BIF_pre_loaded_0,{am_erlang,am_pre_loaded,0,beam_bif_pre_loaded_0,BIF_KIND_HEAVY}},
        {BIF_module_loaded_1,{am_erlang,am_module_loaded,1,beam_bif_module_loaded_1,BIF_KIND_HEAVY}},
        {BIF_SIZE+18u,{am_erlang,am_load_module,2,beam_bif_load_module_2,BIF_KIND_HEAVY}},
        {BIF_get_0,{am_erlang,am_get,0,beam_bif_get_0,BIF_KIND_HEAVY}},
        {BIF_get_keys_0,{am_erlang,am_get_keys,0,beam_bif_get_keys_0,BIF_KIND_HEAVY}},
        {BIF_get_keys_1,{am_erlang,am_get_keys,1,beam_bif_get_keys_1,BIF_KIND_HEAVY}},
        {BIF_hibernate_3,{am_erlang,am_hibernate,3,beam_bif_hibernate_3,BIF_KIND_HEAVY}},
        {BIF_get_1,{am_erlang,am_get,1,beam_bif_get_1,BIF_KIND_HEAVY}},
        {BIF_put_2,{am_erlang,am_put,2,beam_bif_put_2,BIF_KIND_HEAVY}},
        {BIF_erase_0,{am_erlang,am_erase,0,beam_bif_erase_0,BIF_KIND_HEAVY}},
        {BIF_erase_1,{am_erlang,am_erase,1,beam_bif_erase_1,BIF_KIND_HEAVY}},
        {BIF_error_2,{am_erlang,am_error,2,beam_bif_error_2,BIF_KIND_HEAVY}},
        {BIF_make_tuple_2,{am_erlang,am_make_tuple,2,beam_bif_make_tuple_2,BIF_KIND_HEAVY}},
        {BIF_tuple_to_list_1,{am_erlang,am_tuple_to_list,1,beam_bif_tuple_to_list_1,BIF_KIND_HEAVY}},
        {BIF_list_to_tuple_1,{am_erlang,am_list_to_tuple,1,beam_bif_list_to_tuple_1,BIF_KIND_HEAVY}},
        {BIF_floor_1,{am_erlang,am_floor,1,beam_bif_floor_1,BIF_KIND_HEAVY}},
        {BIF_ceil_1,{am_erlang,am_ceil,1,beam_bif_ceil_1,BIF_KIND_HEAVY}},
        {BIF_trunc_1,{am_erlang,am_trunc,1,beam_bif_trunc_1,BIF_KIND_HEAVY}},
        {BIF_round_1,{am_erlang,am_round,1,beam_bif_round_1,BIF_KIND_HEAVY}},
        {BIF_float_1,{am_erlang,am_float,1,beam_bif_float_1,BIF_KIND_HEAVY}},
        {BIF_re_import_1,{am_re,am_import,1,beam_bif_re_import_1,BIF_KIND_HEAVY}},
        {BIF_re_version_0,{am_re,am_version,0,beam_bif_re_version_0,BIF_KIND_HEAVY}},
        {BIF_re_run_3,{am_re,am_run,3,beam_bif_re_run_3,BIF_KIND_HEAVY}},
        {BIF_binary_match_2,{am_binary,am_match,2,beam_bif_binary_match_2,BIF_KIND_HEAVY}},
        {BIF_binary_split_2,{am_binary,am_split,2,beam_bif_binary_split_2,BIF_KIND_HEAVY}},
        {BIF_maps_from_list_1,{am_maps,am_from_list,1,beam_bif_maps_from_list_1,BIF_KIND_HEAVY}},
        {BIF_maps_merge_2,{am_maps,am_merge,2,beam_bif_maps_merge_2,BIF_KIND_HEAVY}},
        {BIF_erts_internal_map_next_3,{am_erts_internal,am_map_next,3,beam_bif_map_next_3,BIF_KIND_HEAVY}},
        {BEAM_BIF_LISTS_REVERSE_2,{NIL,NIL,2,beam_bif_lists_reverse_2,BIF_KIND_HEAVY}},
#define BEAM_TYPE_PREDICATE(name, predicate) {BIF_##name##_1,{am_erlang,am_##name,1,beam_bif_##name##_1,BIF_KIND_GUARD}},
#include "type_predicates.def"
#undef BEAM_TYPE_PREDICATE
        {BIF_tuple_size_1,{am_erlang,am_tuple_size,1,beam_bif_tuple_size_1,BIF_KIND_GUARD}},
#define BEAM_DENIAL(id, name, arity, category) {id,{am_erlang,am_##name,arity,beam_bif_deny_##name##_##arity,BIF_KIND_HEAVY}},
#include "capability_denials.def"
#undef BEAM_DENIAL
    };
    size_t i;
    _Static_assert(sizeof(natives)/sizeof(natives[0])==BEAM_NATIVE_COUNT,"native catalog size");
    _Static_assert(BIF_get_module_info_1<BIF_SIZE && BIF_get_module_info_2<BIF_SIZE && BIF_splus_2<BIF_SIZE && BIF_integer_to_binary_1<BIF_SIZE,"native identities");
    _Static_assert(BIF_SIZE<UINT_MAX-BEAM_NATIVE_EXTENSION_COUNT,"native extension identities");
    if(!out) return BEAM_ENGINE_INVALID;
    *out=NULL;
    BeamResourceLimits selected=limits?*limits:beam_resource_defaults();
    if(!beam_resource_limits_valid(selected)) return BEAM_ENGINE_INVALID;
    if(options && options->worker_threads>256) return BEAM_ENGINE_INVALID;
    unsigned workers=options && options->worker_threads?options->worker_threads:default_workers(allocator);
#if defined(BEAM_HOST_DRIVEN)
    workers=1; /* the host's own thread, whatever was asked */
#endif
    if(options && !options->settled && options->settled_context) return BEAM_ENGINE_INVALID;
    status=beam_alloc_domain_create(allocator,&domain);
    if(status!=BEAM_ALLOC_OK) return status==BEAM_ALLOC_INVALID?BEAM_ENGINE_INVALID:BEAM_ENGINE_NO_MEMORY;
    if(beam_alloc_domain_allocate(domain,sizeof(*engine),&memory)!=BEAM_ALLOC_OK) {
        if(beam_alloc_domain_destroy(domain)!=BEAM_ALLOC_OK) abort();
        return BEAM_ENGINE_NO_MEMORY;
    }
    engine=memory; memset(engine,0,sizeof(*engine)); engine->domain=domain; engine->limits=selected;
    if(options) { engine->settled=options->settled; engine->settled_context=options->settled_context; }
    engine->empty_tuple[0]=_make_header(0,_TAG_HEADER_ARITYVAL);
    engine->empty_tuple[1]=THE_NON_VALUE;
    if(beam_numeric_locale_init(&engine->numeric_locale)) { beam_release(domain,engine); if(beam_alloc_domain_destroy(domain)!=BEAM_ALLOC_OK) abort(); return BEAM_ENGINE_NO_MEMORY; }
    if(beam_alloc_domain_allocate(domain,(BIF_SIZE+BEAM_NATIVE_EXTENSION_COUNT)*sizeof(BifEntry),&memory)!=BEAM_ALLOC_OK) {
        release_control(engine); return BEAM_ENGINE_NO_MEMORY;
    }
    catalog=memory; engine->bifs=catalog; memset(catalog,0,(BIF_SIZE+BEAM_NATIVE_EXTENSION_COUNT)*sizeof(*catalog));
    for(i=0;i<BEAM_NATIVE_COUNT;++i) {
        /* Implementations may collect; explicit denials never perform their
         * prohibited effects. Numeric identities alone are not permissions. */
        assert(natives[i].id<BIF_SIZE+BEAM_NATIVE_EXTENSION_COUNT && !catalog[natives[i].id].f);
        engine->native_ids[i]=natives[i].id;
        catalog[natives[i].id]=natives[i].entry;
    }
    if(beam_executor_init(engine,workers)!=BEAM_ENGINE_OK) {
        release_control(engine); return BEAM_ENGINE_NO_MEMORY;
    }
    engine->owner_live=1; *out=engine; return BEAM_ENGINE_OK;
}
void beam_engine_mark_settled(BeamEngine *engine)
{
    if(engine->settled) __atomic_store_n(&engine->settled_pending,1,__ATOMIC_RELEASE);
}
void beam_engine_notify_settled(BeamEngine *engine)
{
    /* Load first: the common case, nothing settled, writes nothing. */
    if(engine->settled && __atomic_load_n(&engine->settled_pending,__ATOMIC_ACQUIRE) &&
       __atomic_exchange_n(&engine->settled_pending,0,__ATOMIC_ACQ_REL))
        engine->settled(engine->settled_context);
}
int beam_engine_is_open(const BeamEngine *engine)
{
    return engine && engine->owner_live && !engine->closed;
}
int beam_engine_host_driven(void)
{
#if defined(BEAM_HOST_DRIVEN)
    return 1;
#else
    return 0;
#endif
}
uint64_t beam_engine_next_timer_ns(BeamEngine *engine)
{
    if(!engine) return UINT64_MAX;
    uint64_t deadline=beam_executor_next_deadline(engine);
    if(deadline==UINT64_MAX) return UINT64_MAX;
    uint64_t now=beam_monotonic_ns();
    return deadline>now?deadline-now:0;
}
BeamEngineStatus beam_engine_create(const BeamSystemAllocator *allocator,BeamEngine **out)
{ return beam_engine_create_with_limits(allocator,NULL,out); }
BeamEngineStatus beam_engine_shutdown(BeamEngine *engine)
{
    if(!engine) return BEAM_ENGINE_INVALID;
    if(!beam_engine_is_open(engine)) return BEAM_ENGINE_CLOSED;
    if(engine->control_borrow) return BEAM_ENGINE_BUSY;
    beam_engine_enter(engine);
    if(__atomic_load_n(&engine->spaces,__ATOMIC_ACQUIRE) || engine->tasks || engine->worlds) {
        beam_engine_leave(engine); return BEAM_ENGINE_BUSY;
    }
    engine->closed=1; /* close admission before dropping serialization to join */
    beam_engine_leave(engine); release_catalog(engine); return BEAM_ENGINE_OK;
}
void beam_engine_release(BeamEngine *engine)
{
    if(!engine) return;
    if(!engine->owner_live) abort(); /* duplicate consumption of an internal handle */
    if(engine->control_borrow) { engine->owner_live=0; return; }
    if(engine->sync_ready) {
        beam_engine_enter(engine); engine->owner_live=0; beam_engine_leave(engine);
    } else {
        engine->owner_live=0; beam_engine_release_detached(engine);
    }
}
int beam_engine_is_detached(const BeamEngine *engine)
{
    return !engine->owner_live && !__atomic_load_n(&engine->spaces,__ATOMIC_ACQUIRE) &&
        !engine->tasks && !engine->worlds && !engine->control_borrow;
}
void beam_engine_release_detached(BeamEngine *engine)
{
    if(!beam_engine_is_detached(engine)) abort();
    release_control(engine);
}
void beam_engine_space_published(BeamEngine *engine)
{
    if(!beam_engine_is_open(engine) || __atomic_add_fetch(&engine->spaces,1,__ATOMIC_ACQ_REL)==0) abort();
}
void beam_engine_space_released(BeamEngine *engine)
{
    if(__atomic_fetch_sub(&engine->spaces,1,__ATOMIC_ACQ_REL)==0) abort();
    /* Workers retire world code spaces and orphan task controls. Only host
     * leave may decide final disposal with live workers, under the mutex, then
     * unlock and join. No unlocked ownership reads and no worker self-join;
     * without workers only the host thread exists. */
    if(!engine->worker_started && !beam_engine_held(engine) && !engine->control_borrow &&
       beam_engine_is_detached(engine))
        beam_engine_release_detached(engine);
}
