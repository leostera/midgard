// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! The `erlang` functions libbeam runs (libbeam/core/otp/bif-batch-request.txt),
//! one fixture per function or opcode. Each fixture's `entry/1` exercises its
//! function and returns `ok`; denied functions report their capability boundary.

use libbeam::ErrorCode;
use libbeam_tests::engine::{engine, error, isolate, load, ok, reclaim, shutdown};
use libbeam_tests::{beam, etf, source};
use std::collections::BTreeSet;

/// Calls `entry` with `{Function, Mode, 7}`, directly and through a dynamic
/// call, and expects `ok`; then checks that the Isolate still works and is
/// reclaimed completely.
fn execute_contract(module: &str, function: &str) {
    let code = beam(module);
    for mode in ["direct", "dynamic"] {
        let engine = engine();
        {
            let mut isolate = isolate(&engine);
            load(&mut isolate, &[&code]);
            let payload = etf::contract_request(function, mode);
            let mut call = isolate.start(module, "entry", &payload).unwrap();
            assert_eq!(ok(&mut call), b"ok", "{module} in {mode} mode");
            // A successful contract must not leave the world unusable or replace code.
            let mut identity = isolate.call(module, "identity", &payload).unwrap();
            assert_eq!(ok(&mut identity), payload);
            drop((call, identity));
            reclaim(&mut isolate);
        }
        shutdown(engine);
    }
}

/// Loading succeeds, the call reports the capability boundary, and neither
/// the Isolate nor a peer running the same module is affected.
fn denied(module: &str, mfa: &str, category: &str) {
    let code = beam(module);
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        let mut peer = libbeam_tests::engine::isolate(&engine);
        load(&mut isolate, &[&code]);
        load(&mut peer, &[&code]);
        let mut call = isolate.start(module, "entry", &[]).unwrap();
        let failure = error(&mut call);
        assert_eq!(failure.code, ErrorCode::CapabilityDenied);
        assert_eq!(failure.message, format!("erlang:{mfa} denied: {category}"));
        // A settled call keeps its outcome.
        assert_eq!(error(&mut call), failure);
        drop(call);
        assert!(!isolate.resource_usage().unwrap().closed, "a denial doesn't close the Isolate");
        let payload = b"ok";
        let mut reused = isolate.call(module, "identity", payload).unwrap();
        assert_eq!(ok(&mut reused), payload);
        let mut unaffected = peer.start(module, "identity", payload).unwrap();
        assert_eq!(ok(&mut unaffected), payload);
        drop((reused, unaffected));
        reclaim(&mut isolate);
        reclaim(&mut peer);
    }
    shutdown(engine);
}

macro_rules! contracts {
    ($($name:ident: $module:literal, $function:literal;)*) => {
        $( #[test] fn $name() { execute_contract($module, $function); } )*
    };
}

macro_rules! denials {
    ($($name:ident: $module:literal, $mfa:literal, $category:literal;)*) => {
        $( #[test] fn $name() { denied($module, $mfa, $category); } )*
    };
}

contracts! {
    bif_alias_0_test: "bif_alias_0", "alias";
    bif_alias_1_test: "bif_alias_1", "alias";
    bif_and_2_test: "bif_and_2", "and";
    bif_apply_2_test: "bif_apply_2", "apply";
    bif_binary_to_integer_2_test: "bif_binary_to_integer_2", "binary_to_integer";
    bif_binary_to_list_1_test: "bif_binary_to_list_1", "binary_to_list";
    bif_binary_to_list_3_test: "bif_binary_to_list_3", "binary_to_list";
    bif_bit_size_1_test: "bif_bit_size_1", "bit_size";
    bif_bitstring_to_list_1_test: "bif_bitstring_to_list_1", "bitstring_to_list";
    bif_bump_reductions_1_test: "bif_bump_reductions_1", "bump_reductions";
    bif_cancel_timer_1_test: "bif_cancel_timer_1", "cancel_timer";
    bif_cancel_timer_2_test: "bif_cancel_timer_2", "cancel_timer";
    bif_ceil_1_test: "bif_ceil_1", "ceil";
    bif_convert_time_unit_3_test: "bif_convert_time_unit_3", "convert_time_unit";
    bif_decode_packet_3_test: "bif_decode_packet_3", "decode_packet";
    bif_demonitor_1_test: "bif_demonitor_1", "demonitor";
    bif_divide_2_test: "bif_divide_2", "/";
    bif_dt_restore_tag_1_test: "bif_dt_restore_tag_1", "dt_restore_tag";
    bif_dt_spread_tag_1_test: "bif_dt_spread_tag_1", "dt_spread_tag";
    bif_erase_0_test: "bif_erase_0", "erase";
    bif_exit_1_test: "bif_exit_1", "exit";
    bif_external_size_1_test: "bif_external_size_1", "external_size";
    bif_float_1_test: "bif_float_1", "float";
    bif_float_to_list_1_test: "bif_float_to_list_1", "float_to_list";
    bif_float_to_list_2_test: "bif_float_to_list_2", "float_to_list";
    bif_fun_info_1_test: "bif_fun_info_1", "fun_info";
    bif_fun_info_2_test: "bif_fun_info_2", "fun_info";
    bif_fun_info_mfa_1_test: "bif_fun_info_mfa_1", "fun_info_mfa";
    bif_fun_to_list_1_test: "bif_fun_to_list_1", "fun_to_list";
    bif_garbage_collect_0_test: "bif_garbage_collect_0", "garbage_collect";
    bif_garbage_collect_1_test: "bif_garbage_collect_1", "garbage_collect";
    bif_get_0_test: "bif_get_0", "get";
    bif_get_cookie_0_test: "bif_get_cookie_0", "get_cookie";
    bif_get_keys_0_test: "bif_get_keys_0", "get_keys";
    bif_get_keys_1_test: "bif_get_keys_1", "get_keys";
    bif_group_leader_0_test: "bif_group_leader_0", "group_leader";
    bif_group_leader_2_test: "bif_group_leader_2", "group_leader";
    bif_hibernate_0_test: "bif_hibernate_0", "hibernate";
    bif_hibernate_3_test: "bif_hibernate_3", "hibernate";
    bif_insert_element_3_test: "bif_insert_element_3", "insert_element";
    bif_integer_to_list_1_test: "bif_integer_to_list_1", "integer_to_list";
    bif_integer_to_list_2_test: "bif_integer_to_list_2", "integer_to_list";
    bif_iolist_size_1_test: "bif_iolist_size_1", "iolist_size";
    bif_iolist_to_iovec_1_test: "bif_iolist_to_iovec_1", "iolist_to_iovec";
    bif_is_alive_0_test: "bif_is_alive_0", "is_alive";
    bif_is_bitstring_1_test: "bif_is_bitstring_1", "is_bitstring";
    bif_is_boolean_1_test: "bif_is_boolean_1", "is_boolean";
    bif_is_builtin_3_test: "bif_is_builtin_3", "is_builtin";
    bif_is_float_1_test: "bif_is_float_1", "is_float";
    bif_is_integer_3_test: "bif_is_integer_3", "is_integer";
    bif_is_map_1_test: "bif_is_map_1", "is_map";
    bif_is_number_1_test: "bif_is_number_1", "is_number";
    bif_is_pid_1_test: "bif_is_pid_1", "is_pid";
    bif_is_port_1_test: "bif_is_port_1", "is_port";
    bif_is_process_alive_1_test: "bif_is_process_alive_1", "is_process_alive";
    bif_is_record_2_test: "bif_is_record_2", "is_record";
    bif_is_record_3_test: "bif_is_record_3", "is_record";
    bif_is_reference_1_test: "bif_is_reference_1", "is_reference";
    bif_is_tuple_1_test: "bif_is_tuple_1", "is_tuple";
    bif_link_1_test: "bif_link_1", "link";
    bif_list_to_atom_1_test: "bif_list_to_atom_1", "list_to_atom";
    bif_list_to_binary_1_test: "bif_list_to_binary_1", "list_to_binary";
    bif_list_to_bitstring_1_test: "bif_list_to_bitstring_1", "list_to_bitstring";
    bif_list_to_existing_atom_1_test: "bif_list_to_existing_atom_1", "list_to_existing_atom";
    bif_list_to_float_1_test: "bif_list_to_float_1", "list_to_float";
    bif_list_to_integer_2_test: "bif_list_to_integer_2", "list_to_integer";
    bif_list_to_pid_1_test: "bif_list_to_pid_1", "list_to_pid";
    bif_list_to_port_1_test: "bif_list_to_port_1", "list_to_port";
    bif_list_to_ref_1_test: "bif_list_to_ref_1", "list_to_ref";
    bif_loaded_0_test: "bif_loaded_0", "loaded";
    bif_localtime_0_test: "bif_localtime_0", "localtime";
    bif_localtime_to_universaltime_1_test: "bif_localtime_to_universaltime_1", "localtime_to_universaltime";
    bif_localtime_to_universaltime_2_test: "bif_localtime_to_universaltime_2", "localtime_to_universaltime";
    bif_make_fun_3_test: "bif_make_fun_3", "make_fun";
    bif_match_spec_test_3_test: "bif_match_spec_test_3", "match_spec_test";
    bif_md5_1_test: "bif_md5_1", "md5";
    bif_md5_final_1_test: "bif_md5_final_1", "md5_final";
    bif_md5_init_0_test: "bif_md5_init_0", "md5_init";
    bif_md5_update_2_test: "bif_md5_update_2", "md5_update";
    bif_memory_0_test: "bif_memory_0", "memory";
    bif_memory_1_test: "bif_memory_1", "memory";
    bif_monitor_2_test: "bif_monitor_2", "monitor";
    bif_monitor_3_test: "bif_monitor_3", "monitor";
    bif_monotonic_time_0_test: "bif_monotonic_time_0", "monotonic_time";
    bif_monotonic_time_1_test: "bif_monotonic_time_1", "monotonic_time";
    bif_nif_error_1_test: "bif_nif_error_1", "nif_error";
    bif_node_1_test: "bif_node_1", "node";
    bif_nodes_0_test: "bif_nodes_0", "nodes";
    bif_nodes_1_test: "bif_nodes_1", "nodes";
    bif_nodes_2_test: "bif_nodes_2", "nodes";
    bif_or_2_test: "bif_or_2", "or";
    bif_phash2_1_test: "bif_phash2_1", "phash2";
    bif_phash2_2_test: "bif_phash2_2", "phash2";
    bif_phash_2_test: "bif_phash_2", "phash";
    bif_pid_to_list_1_test: "bif_pid_to_list_1", "pid_to_list";
    bif_port_get_data_1_test: "bif_port_get_data_1", "port_get_data";
    bif_port_info_1_test: "bif_port_info_1", "port_info";
    bif_port_info_2_test: "bif_port_info_2", "port_info";
    bif_port_to_list_1_test: "bif_port_to_list_1", "port_to_list";
    bif_ports_0_test: "bif_ports_0", "ports";
    bif_posixtime_to_universaltime_1_test: "bif_posixtime_to_universaltime_1", "posixtime_to_universaltime";
    bif_pre_loaded_0_test: "bif_pre_loaded_0", "pre_loaded";
    bif_process_flag_2_test: "bif_process_flag_2", "process_flag";
    bif_process_flag_3_test: "bif_process_flag_3", "process_flag";
    bif_process_info_1_test: "bif_process_info_1", "process_info";
    bif_processes_0_test: "bif_processes_0", "processes";
    bif_processes_iterator_0_test: "bif_processes_iterator_0", "processes_iterator";
    bif_processes_next_1_test: "bif_processes_next_1", "processes_next";
    bif_read_timer_1_test: "bif_read_timer_1", "read_timer";
    bif_ref_to_list_1_test: "bif_ref_to_list_1", "ref_to_list";
    bif_registered_0_test: "bif_registered_0", "registered";
    bif_round_1_test: "bif_round_1", "round";
    bif_send_2_test: "bif_send_2", "send";
    bif_send_3_test: "bif_send_3", "send";
    bif_send_after_3_test: "bif_send_after_3", "send_after";
    bif_send_after_4_test: "bif_send_after_4", "send_after";
    bif_spawn_2_test: "bif_spawn_2", "spawn";
    bif_spawn_4_test: "bif_spawn_4", "spawn";
    bif_spawn_link_1_test: "bif_spawn_link_1", "spawn_link";
    bif_spawn_link_2_test: "bif_spawn_link_2", "spawn_link";
    bif_spawn_link_3_test: "bif_spawn_link_3", "spawn_link";
    bif_spawn_link_4_test: "bif_spawn_link_4", "spawn_link";
    bif_spawn_monitor_2_test: "bif_spawn_monitor_2", "spawn_monitor";
    bif_spawn_monitor_3_test: "bif_spawn_monitor_3", "spawn_monitor";
    bif_spawn_monitor_4_test: "bif_spawn_monitor_4", "spawn_monitor";
    bif_spawn_opt_2_test: "bif_spawn_opt_2", "spawn_opt";
    bif_spawn_opt_3_test: "bif_spawn_opt_3", "spawn_opt";
    bif_spawn_opt_5_test: "bif_spawn_opt_5", "spawn_opt";
    bif_spawn_request_5_test: "bif_spawn_request_5", "spawn_request";
    bif_spawn_request_abandon_1_test: "bif_spawn_request_abandon_1", "spawn_request_abandon";
    bif_start_timer_3_test: "bif_start_timer_3", "start_timer";
    bif_start_timer_4_test: "bif_start_timer_4", "start_timer";
    bif_statistics_1_test: "bif_statistics_1", "statistics";
    bif_system_info_1_test: "bif_system_info_1", "system_info";
    bif_system_time_0_test: "bif_system_time_0", "system_time";
    bif_system_time_1_test: "bif_system_time_1", "system_time";
    bif_term_to_binary_1_test: "bif_term_to_binary_1", "term_to_binary";
    bif_term_to_binary_2_test: "bif_term_to_binary_2", "term_to_binary";
    bif_time_offset_0_test: "bif_time_offset_0", "time_offset";
    bif_time_offset_1_test: "bif_time_offset_1", "time_offset";
    bif_timestamp_0_test: "bif_timestamp_0", "timestamp";
    bif_trunc_1_test: "bif_trunc_1", "trunc";
    bif_tuple_size_1_test: "bif_tuple_size_1", "tuple_size";
    bif_unalias_1_test: "bif_unalias_1", "unalias";
    bif_unary_plus_1_test: "bif_unary_plus_1", "+";
    bif_unique_integer_0_test: "bif_unique_integer_0", "unique_integer";
    bif_unique_integer_1_test: "bif_unique_integer_1", "unique_integer";
    bif_universaltime_0_test: "bif_universaltime_0", "universaltime";
    bif_universaltime_to_localtime_1_test: "bif_universaltime_to_localtime_1", "universaltime_to_localtime";
    bif_universaltime_to_posixtime_1_test: "bif_universaltime_to_posixtime_1", "universaltime_to_posixtime";
    bif_unlink_1_test: "bif_unlink_1", "unlink";
    bif_unregister_1_test: "bif_unregister_1", "unregister";
    bif_whereis_1_test: "bif_whereis_1", "whereis";
    bif_xor_2_test: "bif_xor_2", "xor";
    bif_yield_0_test: "bif_yield_0", "yield";
    bitstring_get_binary_all_opcode_test: "bitstring_get_binary_all_opcode", "get_binary_all2_and_integer_small_imm";
    bitstring_get_integer_opcode_test: "bitstring_get_integer_opcode", "get_integer_8";
    bitstring_test_unit_opcode_test: "bitstring_test_unit_opcode", "bs_test_unit";
    bitwise_bnot_opcode_test: "bitwise_bnot_opcode", "bnot";
    bitwise_bxor_opcode_test: "bitwise_bxor_opcode", "bxor";
    call_error_handler_opcode_test: "call_error_handler_opcode", "call_error_handler";
    call_light_bif_opcode_test: "call_light_bif_opcode", "call_light_bif";
    debug_line_opcode_test: "debug_line_opcode", "debug_line";
    line_breakpoint_opcodes_test: "line_breakpoint_opcodes", "line_breakpoint";
    mixed_div_opcode_test: "mixed_div_opcode", "div";
    native_record_opcode_test: "native_record_opcode", "entry";
    nif_start_opcode_test: "nif_start_opcode", "nif_start";
    wait_error_opcode_test: "wait_error_opcode", "wait_error";
}

denials! {
    bif_call_on_load_function_1_test: "bif_call_on_load_function_1", "call_on_load_function/1", "CODE_LOADING";
    bif_delete_module_1_test: "bif_delete_module_1", "delete_module/1", "CODE_LOADING";
    bif_disconnect_node_1_test: "bif_disconnect_node_1", "disconnect_node/1", "DISTRIBUTION";
    bif_display_1_test: "bif_display_1", "display/1", "HOST_OUTPUT";
    bif_display_string_1_test: "bif_display_string_1", "display_string/1", "HOST_OUTPUT";
    bif_display_string_2_test: "bif_display_string_2", "display_string/2", "HOST_OUTPUT";
    bif_dist_ctrl_put_data_2_test: "bif_dist_ctrl_put_data_2", "dist_ctrl_put_data/2", "DISTRIBUTION";
    bif_finish_after_on_load_2_test: "bif_finish_after_on_load_2", "finish_after_on_load/2", "CODE_LOADING";
    bif_finish_loading_1_test: "bif_finish_loading_1", "finish_loading/1", "CODE_LOADING";
    bif_halt_0_test: "bif_halt_0", "halt/0", "HOST_CONTROL";
    bif_halt_1_test: "bif_halt_1", "halt/1", "HOST_CONTROL";
    bif_halt_2_test: "bif_halt_2", "halt/2", "HOST_CONTROL";
    bif_has_prepared_code_on_load_1_test: "bif_has_prepared_code_on_load_1", "has_prepared_code_on_load/1", "CODE_LOADING";
    bif_load_nif_2_test: "bif_load_nif_2", "load_nif/2", "NATIVE_LIBRARY";
    bif_monitor_node_2_test: "bif_monitor_node_2", "monitor_node/2", "DISTRIBUTION";
    bif_monitor_node_3_test: "bif_monitor_node_3", "monitor_node/3", "DISTRIBUTION";
    bif_open_port_2_test: "bif_open_port_2", "open_port/2", "HOST_PORT";
    bif_port_close_1_test: "bif_port_close_1", "port_close/1", "HOST_PORT";
    bif_port_command_2_test: "bif_port_command_2", "port_command/2", "HOST_PORT";
    bif_port_command_3_test: "bif_port_command_3", "port_command/3", "HOST_PORT";
    bif_port_connect_2_test: "bif_port_connect_2", "port_connect/2", "HOST_PORT";
    bif_port_control_3_test: "bif_port_control_3", "port_control/3", "HOST_PORT";
    bif_port_set_data_2_test: "bif_port_set_data_2", "port_set_data/2", "HOST_PORT";
    bif_prepare_loading_2_test: "bif_prepare_loading_2", "prepare_loading/2", "CODE_LOADING";
    bif_process_display_2_test: "bif_process_display_2", "process_display/2", "HOST_OUTPUT";
    bif_purge_module_1_test: "bif_purge_module_1", "purge_module/1", "CODE_LOADING";
    bif_set_cookie_2_test: "bif_set_cookie_2", "set_cookie/2", "DISTRIBUTION";
    bif_setnode_2_test: "bif_setnode_2", "setnode/2", "DISTRIBUTION";
    bif_system_flag_2_test: "bif_system_flag_2", "system_flag/2", "HOST_CONTROL";
    bif_trace_3_test: "bif_trace_3", "trace/3", "HOST_CONTROL";
    bif_trace_info_2_test: "bif_trace_info_2", "trace_info/2", "HOST_CONTROL";
    bif_trace_pattern_3_test: "bif_trace_pattern_3", "trace_pattern/3", "HOST_CONTROL";
}
/// load_module/2 acknowledges only code that is already published; it never
/// installs its payload.
#[test]
fn bif_load_module_2_test() {
    let module = "bif_load_module_2";
    let code = beam(module);
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        load(&mut isolate, &[&code]);
        let not_beam = b"not BEAM";
        let mut present = isolate.start(module, "present", not_beam).unwrap();
        assert_eq!(ok(&mut present), b"already loaded");
        let mut absent = isolate.call(module, "absent", not_beam).unwrap();
        let failure = error(&mut absent);
        assert_eq!(failure.code, ErrorCode::CapabilityDenied);
        assert_eq!(failure.message, "erlang:load_module/2 denied: CODE_LOADING");
        let mut invalid = isolate.call(module, "bad_type", not_beam).unwrap();
        assert_eq!(error(&mut invalid).code, ErrorCode::Exception);
        let mut retained = isolate.call(module, "identity", not_beam).unwrap();
        assert_eq!(ok(&mut retained), not_beam);
        drop((present, absent, invalid, retained));
        reclaim(&mut isolate);
    }
    shutdown(engine);
}

/// Every requested function has exactly one test here, named after it.
#[test]
fn bif_mfa_inventory_test() {
    let request = std::fs::read_to_string(source("libbeam/core/otp/bif-batch-request.txt")).unwrap();
    let mut requested = BTreeSet::new();
    let mut expected = BTreeSet::new();
    for line in request.lines().filter(|line| !line.is_empty() && !line.starts_with('#')) {
        assert!(requested.insert(line), "duplicate request: {line}");
        let (function, arity) = line.rsplit_once('/').unwrap_or_else(|| panic!("not an MFA: {line}"));
        let function = function.strip_prefix('\'').and_then(|f| f.strip_suffix('\'')).unwrap_or(function);
        let function = match function {
            "+" => "unary_plus",
            "/" => "divide",
            other => other,
        };
        assert!(expected.insert(format!("bif_{function}_{arity}_test")), "two requests share a test: {line}");
    }
    assert_eq!(requested.len(), 188);

    // Read the declarations themselves, not a second list that could disagree.
    let tests = std::fs::read_to_string(source("libbeam/tests/tests/bifs.rs")).unwrap();
    let declaration = |line: &str| -> Option<String> {
        let line = line.trim_start();
        let name = line.strip_prefix("fn ").unwrap_or(line);
        let end = name.find(|c: char| !(c.is_ascii_alphanumeric() || c == '_'))?;
        let name = &name[..end];
        let numbered = name.strip_suffix("_test")?.rsplit_once('_')?.1.bytes().all(|b| b.is_ascii_digit());
        (name.starts_with("bif_") && numbered && name.len() < line.len()).then(|| name.to_string())
    };
    let mut declared = BTreeSet::new();
    for name in tests.lines().filter_map(declaration) {
        assert!(declared.insert(name.clone()), "two tests named {name}");
    }
    assert_eq!(declared, expected);
}

/// The functions libbeam denies, and the capability each one names, are the
/// reviewed policy: one declaration each in capability_denials.def.
#[test]
fn denial_declarations_match_policy() {
    let policy: std::collections::BTreeMap<&str, &str> = [
        ("call_on_load_function/1", "CODE_LOADING"),
        ("delete_module/1", "CODE_LOADING"),
        ("disconnect_node/1", "DISTRIBUTION"),
        ("display/1", "HOST_OUTPUT"),
        ("display_string/1", "HOST_OUTPUT"),
        ("display_string/2", "HOST_OUTPUT"),
        ("dist_ctrl_put_data/2", "DISTRIBUTION"),
        ("finish_after_on_load/2", "CODE_LOADING"),
        ("finish_loading/1", "CODE_LOADING"),
        ("halt/0", "HOST_CONTROL"),
        ("halt/1", "HOST_CONTROL"),
        ("halt/2", "HOST_CONTROL"),
        ("has_prepared_code_on_load/1", "CODE_LOADING"),
        ("load_nif/2", "NATIVE_LIBRARY"),
        ("monitor_node/2", "DISTRIBUTION"),
        ("monitor_node/3", "DISTRIBUTION"),
        ("open_port/2", "HOST_PORT"),
        ("port_close/1", "HOST_PORT"),
        ("port_command/2", "HOST_PORT"),
        ("port_command/3", "HOST_PORT"),
        ("port_connect/2", "HOST_PORT"),
        ("port_control/3", "HOST_PORT"),
        ("port_set_data/2", "HOST_PORT"),
        ("prepare_loading/2", "CODE_LOADING"),
        ("process_display/2", "HOST_OUTPUT"),
        ("purge_module/1", "CODE_LOADING"),
        ("set_cookie/2", "DISTRIBUTION"),
        ("setnode/2", "DISTRIBUTION"),
        ("system_flag/2", "HOST_CONTROL"),
        ("trace/3", "HOST_CONTROL"),
        ("trace_info/2", "HOST_CONTROL"),
        ("trace_pattern/3", "HOST_CONTROL"),
    ]
    .into_iter()
    .collect();
    let declarations = std::fs::read_to_string(source("libbeam/core/capability_denials.def")).unwrap();
    let pattern = regex::Regex::new(r"(?m)^BEAM_DENIAL\(([^,]+), (\w+), (\d+), (\w+)\)$").unwrap();
    let mut declared = std::collections::BTreeMap::new();
    let mut identities = BTreeSet::new();
    for capture in pattern.captures_iter(&declarations) {
        let mfa = format!("{}/{}", &capture[2], &capture[3]);
        assert!(identities.insert(capture[1].to_string()), "{} declared twice", &capture[1]);
        assert!(declared.insert(mfa.clone(), capture[4].to_string()).is_none(), "{mfa} declared twice");
    }
    let declared: std::collections::BTreeMap<&str, &str> =
        declared.iter().map(|(mfa, category)| (mfa.as_str(), category.as_str())).collect();
    assert_eq!(declared, policy);
}
