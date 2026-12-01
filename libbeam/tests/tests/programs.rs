// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! libbeam's C and C++ test programs, one Cargo test per run. Each runs in its
//! own process, with the fixtures it reads as arguments.

use libbeam_tests::{c_test, fixture, generated, source};

c_test!(
    api_batch_admission,
    "api_batch_admission_test",
    fixture("batch_alpha"),
    fixture("batch_beta"),
    fixture("batch_unsupported")
);

c_test!(api_binary_build, "api_binary_build_test", fixture("binary_construct_slice"), fixture("binary_control_slice"));

c_test!(api_capability_execution, "api_capability_test", fixture("capability_slice"));

c_test!(api_engine_lifetime, "api_engine_test");

c_test!(api_literal_funs_test, "api_literal_funs_test", fixture("literal_dispatch"), fixture("literal_dispatch_impl"));

c_test!(api_memory_execution, "api_memory_test", fixture("memory_slice"));
c_test!(api_memory_gate, "api_memory_test");

c_test!(
    api_send_execution,
    "api_send_test",
    fixture("send_slice"),
    fixture("monitor_slice"),
    fixture("group_leader_slice"),
    fixture("process_flag_slice")
);

c_test!(api_settled_test, "api_settled_test", fixture("async_slice"));

c_test!(api_work_gate, "api_work_test");
c_test!(api_work_runtime, "api_work_test", fixture("work_slice"));

c_test!(
    api_world_execution,
    "api_world_test",
    fixture("async_slice"),
    fixture("code_large"),
    fixture("local_slice"),
    fixture("compare_slice"),
    fixture("shape_slice"),
    fixture("add_slice"),
    fixture("decimal_slice"),
    fixture("pid_slice"),
    fixture("fun_slice")
);

c_test!(api_writable_init, "api_writable_init_test", fixture("writable_init_slice"));

c_test!(append_inference_test, "append_inference_test", fixture("binary_create_slice"));

c_test!(bor_test, "bor_test", source("libbeam/examples/hello_worker_http/bor_slice.beam"));

c_test!(c_api_native_test, "c_api_native_test", fixture("native_stub"), fixture("native_caller"));

c_test!(c_api_test, "c_api_test", fixture("async_slice"), fixture("virtual_clock"));

c_test!(
    callback_append_execution_test,
    "callback_append_execution_test",
    source("libbeam/examples/hello_worker_http/callback_append_slice.beam")
);

c_test!(
    checked_list_rxr_test,
    "checked_list_test",
    source("libbeam/examples/hello_worker_http/checked_list_rxr_slice.beam")
);
c_test!(checked_list_test, "checked_list_test", source("libbeam/examples/hello_worker_http/checked_list_slice.beam"));
c_test!(
    checked_list_tl_test,
    "checked_list_test",
    source("libbeam/examples/hello_worker_http/checked_list_tl_slice.beam")
);
c_test!(
    checked_list_x_test,
    "checked_list_test",
    source("libbeam/examples/hello_worker_http/checked_list_x_slice.beam")
);

c_test!(unix codec_test, "codec_test", libbeam_tests::program("bridge"));

c_test!(core_abs_execution, "core_abs_test", fixture("abs_slice"));

c_test!(unix add_execution, "core_add_test", fixture("add_slice"));

c_test!(core_allocation_lifetime, "core_alloc_test");

c_test!(core_apply_components, "core_apply_test", fixture("apply_host"), fixture("apply_target"));

c_test!(core_atom_list_execution, "core_atom_list_test", fixture("atom_list_slice"));

c_test!(
    core_batch_admission,
    "core_batch_admission_test",
    fixture("batch_alpha"),
    fixture("batch_beta"),
    fixture("batch_unsupported"),
    fixture("batch_gamma"),
    fixture("batch_conflict/batch_alpha")
);

c_test!(core_beam_image_lifetime, "core_beam_image_test");
c_test!(native_fixture, "core_beam_image_test", fixture("first_slice"));

c_test!(a_program, "core_beam_program_test", fixture("probe_a/probe"));
c_test!(b_program, "core_beam_program_test", fixture("probe_b/probe"));
c_test!(binary_program, "core_beam_program_test", fixture("binary_slice"));
c_test!(core_beam_program_lifetime, "core_beam_program_test");
c_test!(native_program, "core_beam_program_test", fixture("first_slice"));

c_test!(core_abs_work, "core_bif_work_test", fixture("abs_slice"), "abs_slice");
c_test!(
    core_apply_fun_work,
    "core_bif_work_test",
    fixture("apply_host"),
    "apply_host",
    "--entry",
    "fun_copy",
    "fun_bad",
    "fun_badarity",
    "fun_badargs"
);
c_test!(core_apply_work, "core_bif_work_test", fixture("apply_host"), "apply_host");
c_test!(core_atom_list_work, "core_bif_work_test", fixture("atom_list_slice"), "atom_list_slice");
c_test!(core_atom_predicate_work, "core_bif_work_test", fixture("atom_predicate_slice"), "atom_predicate_slice");
c_test!(
    core_binary_list_range_work,
    "core_bif_work_test",
    fixture("binary_list_range_slice"),
    "binary_list_range_slice"
);
c_test!(core_binary_list_work, "core_bif_work_test", fixture("binary_list_slice"), "binary_list_slice");
c_test!(core_binary_predicate_work, "core_bif_work_test", fixture("binary_predicate_slice"), "binary_predicate_slice");
c_test!(core_bit_size_work, "core_bif_work_test", fixture("bit_size_slice"), "bit_size_slice", "bad");
c_test!(
    core_boolean_work,
    "core_bif_work_test",
    fixture("boolean_slice"),
    "boolean_slice",
    "bad_and",
    "bad_or",
    "bad_xor"
);
c_test!(core_dict_work, "core_bif_work_test", fixture("dict_slice"), "dict_slice");
c_test!(core_div_work, "core_bif_work_test", fixture("div_slice"), "div_slice");
c_test!(core_error2_work, "core_bif_work_test", fixture("error2_slice"), "error2_slice");
c_test!(core_external_decode_work, "core_bif_work_test", fixture("external_slice"), "external_slice");
c_test!(core_floor_work, "core_bif_work_test", fixture("floor_slice"), "floor_slice");
c_test!(
    core_function_exported_work,
    "core_bif_work_test",
    fixture("function_exported_slice"),
    "function_exported_slice"
);
c_test!(core_gc_collect_work, "core_bif_work_test", fixture("gc_collect_slice"), "gc_collect_slice", "invalid");
c_test!(
    core_group_leader_work,
    "core_bif_work_test",
    fixture("group_leader_slice"),
    "group_leader_slice",
    "invalid",
    "invalid_target",
    "dead_target"
);
c_test!(
    core_hash_work,
    "core_bif_work_test",
    fixture("hash_slice"),
    "hash_slice",
    "zero",
    "negative",
    "too_large",
    "wrong_type"
);
c_test!(
    core_integer_list_work,
    "core_bif_work_test",
    fixture("radix_slice"),
    "radix_slice",
    "--entry",
    "list_copy",
    "bad_integer",
    "bad_integer_two",
    "bad_integer_base"
);
c_test!(
    core_integer_predicate_work,
    "core_bif_work_test",
    fixture("integer_predicate_slice"),
    "integer_predicate_slice"
);
c_test!(
    core_iolist_size_work,
    "core_bif_work_test",
    fixture("iolist_size_slice"),
    "iolist_size_slice",
    "bad_head",
    "bad_negative",
    "bad_tail",
    "bad_bits"
);
c_test!(core_list_integer_work, "core_bif_work_test", fixture("list_integer_slice"), "list_integer_slice");
c_test!(core_list_parts_work, "core_bif_work_test", fixture("list_parts_slice"), "list_parts_slice");
c_test!(core_list_predicate_work, "core_bif_work_test", fixture("list_predicate_slice"), "list_predicate_slice");
c_test!(core_list_tuple_work, "core_bif_work_test", fixture("list_tuple_slice"), "list_tuple_slice");
c_test!(core_make_tuple_work, "core_bif_work_test", fixture("make_tuple_slice"), "make_tuple_slice");
c_test!(core_map_key_work, "core_bif_work_test", fixture("map_key_slice"), "map_key_slice");
c_test!(core_min_work, "core_bif_work_test", fixture("min_slice"), "min_slice");
c_test!(core_module_loaded_work, "core_bif_work_test", fixture("module_loaded_slice"), "module_loaded_slice");
c_test!(core_monitor_work, "core_bif_work_test", fixture("monitor_slice"), "monitor_slice", "--entry", "self_monitor");
c_test!(core_negate_work, "core_bif_work_test", fixture("negate_slice"), "negate_slice");
c_test!(core_node_work, "core_bif_work_test", fixture("node_slice"), "node_slice", "bad_container");
c_test!(core_not_work, "core_bif_work_test", fixture("not_slice"), "not_slice");
c_test!(
    core_positive_work,
    "core_bif_work_test",
    fixture("negate_slice"),
    "negate_slice",
    "--entry",
    "positive_copy",
    "positive_bad"
);
c_test!(
    core_process_flag_work,
    "core_bif_work_test",
    fixture("process_flag_slice"),
    "process_flag_slice",
    "bad_value",
    "bad_flag"
);
c_test!(core_process_info_work, "core_bif_work_test", fixture("process_info_slice"), "process_info_slice");
c_test!(
    core_radix_work,
    "core_bif_work_test",
    fixture("radix_slice"),
    "radix_slice",
    "bad_digit",
    "bad_base",
    "bad_type",
    "bad_bits"
);
c_test!(core_rem_work, "core_bif_work_test", fixture("rem_slice"), "rem_slice");
c_test!(core_send_work, "core_bif_work_test", fixture("send_slice"), "send_slice");
c_test!(core_setelement_work, "core_bif_work_test", fixture("setelement_slice"), "setelement_slice");
c_test!(
    core_time_unit_work,
    "core_bif_work_test",
    fixture("time_unit_slice"),
    "time_unit_slice",
    "bad_time",
    "bad_from",
    "bad_to"
);
c_test!(core_times_work, "core_bif_work_test", fixture("times_slice"), "times_slice");
c_test!(core_tuple_list_work, "core_bif_work_test", fixture("tuple_list_slice"), "tuple_list_slice");
c_test!(
    core_unique_work,
    "core_bif_work_test",
    fixture("unique_slice"),
    "unique_slice",
    "bad_type",
    "bad_option",
    "bad_tail"
);

c_test!(core_big_components, "core_big_test");

c_test!(
    binary_build_execution,
    "core_binary_build_test",
    fixture("binary_construct_slice"),
    fixture("binary_control_slice")
);
c_test!(
    binary_build_vectors,
    "core_binary_build_test",
    "--reference",
    fixture("binary_construct_slice"),
    fixture("binary_control_slice")
);
c_test!(core_binary_build_gate, "core_binary_build_test");

c_test!(binary_emission, "core_binary_emit_test", fixture("binary_create_slice"), fixture("binary_slice"));
c_test!(core_binary_emit_components, "core_binary_emit_test");

c_test!(binary_flow, "core_binary_flow_test", fixture("binary_flow_slice"));
c_test!(core_binary_flow_proof, "core_binary_flow_test");

c_test!(binary_size_execution, "core_binary_size_test", fixture("binary_slice"));
c_test!(binary_size_vectors, "core_binary_size_test", "--reference");
c_test!(core_binary_size_components, "core_binary_size_test");

c_test!(binary_execution, "core_binary_test", fixture("binary_slice"), fixture("first_slice"), fixture("code_peer"));
c_test!(bit_alias_vectors, "core_binary_test", "--alias-reference", fixture("binary_slice"));
c_test!(core_binary_components, "core_binary_test");

c_test!(binary_transform, "core_binary_transform_test", fixture("binary_create_slice"));
c_test!(core_binary_transform_components, "core_binary_transform_test");

c_test!(binary_vheap_execution, "core_binary_vheap_test", fixture("binary_slice"));
c_test!(core_binary_vheap_policy, "core_binary_vheap_test");

c_test!(unix core_bit_copy_components, "core_bit_copy_test");

c_test!(unix bit_segment_vectors, "core_bit_segment_test", "--reference");
c_test!(unix core_bit_segment_components, "core_bit_segment_test");

c_test!(core_bit_size_test, "core_bit_size_test", fixture("bit_size_slice"), fixture("bit_size_guard_slice"));

c_test!(unix bit_writer_vectors, "core_bit_writer_test", "--reference");
c_test!(unix core_bit_writer_components, "core_bit_writer_test");

c_test!(bs_match_equality_admission, "core_bs_match_equality_test", fixture("bs_match_equality_slice"));

c_test!(core_capability_execution, "core_capability_test", fixture("capability_slice"));

c_test!(a_executable_admission, "core_code_test", "--admit", fixture("probe_a/probe"));
c_test!(b_executable_admission, "core_code_test", "--admit", fixture("probe_b/probe"));
c_test!(core_code_components, "core_code_test");
c_test!(core_code_growth, "core_code_test", "--many", fixture("code_many"));
c_test!(core_execution, "core_code_test", fixture("first_slice"), fixture("code_peer"));

c_test!(unix compare_execution, "core_compare_test", fixture("compare_slice"));
c_test!(unix core_exact_comparison, "core_compare_test");

c_test!(core_decimal_components, "core_decimal_test");
c_test!(decimal_execution, "core_decimal_test", fixture("decimal_slice"));

c_test!(
    core_dict_execution,
    "core_dict_test",
    fixture("dict_slice"),
    fixture("dict_locations"),
    fixture("apply_target")
);

c_test!(core_div_execution, "core_div_test", fixture("div_slice"), source("libbeam/tests/fixtures/div_vectors.txt"));
c_test!(
    core_rem_execution,
    "core_div_test",
    fixture("rem_slice"),
    source("libbeam/tests/fixtures/div_vectors.txt"),
    "rem"
);

c_test!(enabled_line_breakpoint_opcode_test, "core_enabled_line_breakpoint_test", fixture("system_limit_body_opcode"));

c_test!(core_engine_lifetime, "core_engine_test");

c_test!(core_error2_execution, "core_error2_test", fixture("error2_slice"));

c_test!(core_etf_arena, "core_etf_arena_test", fixture("apply_host"));

c_test!(core_exception_components, "core_exception_test");
c_test!(exception_execution, "core_exception_test", fixture("exception_slice"));
c_test!(exception_vectors, "core_exception_test", "--reference", fixture("exception_slice"));

c_test!(unix core_executor_native_lifetime, "core_executor_test");
c_test!(unix executor_execution, "core_executor_test", fixture("async_slice"));

c_test!(core_external_decode_execution, "core_external_decode_test", fixture("external_slice"));

c_test!(core_external_fun_runtime, "core_external_fun_test", fixture("external_fun_slice"));

c_test!(binary_error_vectors, "core_flatmap_test", "--reference", fixture("binary_slice"));
c_test!(core_flatmap_components, "core_flatmap_test");
c_test!(flatmap_execution, "core_flatmap_test", fixture("binary_slice"));

c_test!(
    core_float_execution,
    "core_float_test",
    fixture("float_slice"),
    source("libbeam/tests/fixtures/float-vectors.txt")
);

c_test!(core_ceil_execution, "core_floor_test", fixture("ceil/rounding_slice"), "ceil");
c_test!(core_floor_execution, "core_floor_test", fixture("floor_slice"));
c_test!(core_round_execution, "core_floor_test", fixture("round/rounding_slice"), "round");
c_test!(core_trunc_execution, "core_floor_test", fixture("trunc/rounding_slice"), "trunc");

c_test!(
    core_function_exported_execution,
    "core_function_exported_test",
    fixture("function_exported_slice"),
    fixture("apply_target")
);

c_test!(core_gc_bif_forms, "core_gc_bif_forms_test", fixture("gc_bif_forms"));

c_test!(core_hamt_runtime, "core_hamt_test");

c_test!(core_hash_test, "core_hash_test", fixture("hash_slice"));

c_test!(
    core_atom_predicate_execution,
    "core_integer_predicate_test",
    fixture("atom_predicate_slice"),
    fixture("atom_predicate_literals"),
    "atom"
);
c_test!(
    core_binary_predicate_execution,
    "core_integer_predicate_test",
    fixture("binary_predicate_slice"),
    fixture("binary_predicate_literals"),
    "binary"
);
c_test!(
    core_integer_predicate_execution,
    "core_integer_predicate_test",
    fixture("integer_predicate_slice"),
    fixture("integer_predicate_literals")
);
c_test!(
    core_list_predicate_execution,
    "core_integer_predicate_test",
    fixture("list_predicate_slice"),
    fixture("list_predicate_literals"),
    "list"
);

c_test!(core_iolist_size_test, "core_iolist_size_test", fixture("iolist_size_slice"));

c_test!(core_list_integer_execution, "core_list_integer_test", fixture("list_integer_slice"));

c_test!(core_list_parts_execution, "core_list_parts_test", fixture("list_parts_slice"));

c_test!(core_list_tuple_execution, "core_list_tuple_test", fixture("list_tuple_slice"));

c_test!(core_load_module_execution, "core_load_module_test", fixture("load_module_slice"), fixture("apply_target"));

c_test!(local_execution, "core_local_test", fixture("local_slice"));

c_test!(core_make_tuple_execution, "core_make_tuple_test", fixture("make_tuple_slice"));

c_test!(core_map_execution, "core_map_execution_test", fixture("map_slice"));

c_test!(core_map_key_execution, "core_map_key_test", fixture("map_key_slice"));

c_test!(core_map_runtime, "core_map_test");

c_test!(core_max_execution, "core_max_test", fixture("max_slice"));
c_test!(core_min_execution, "core_max_test", fixture("min_slice"), "min");

c_test!(core_memory_gc, "core_memory_test", fixture("memory_slice"));
c_test!(core_memory_scope, "core_memory_test");

c_test!(
    core_module_loaded_execution,
    "core_module_loaded_test",
    fixture("module_loaded_slice"),
    fixture("apply_target"),
    fixture("module_on_load_refused")
);

c_test!(native_record_check_opcodes_test, "core_native_record_check_test", fixture("native_record_check_opcode"));

c_test!(
    native_record_external_test,
    "core_native_record_external_test",
    fixture("native_record_public"),
    fixture("native_record_external")
);

c_test!(core_negate_execution, "core_negate_test", fixture("negate_slice"), fixture("positive_guard_slice"));

c_test!(nif_opcode_guest_refusal_test, "core_nif_opcode_test", fixture("native_record_check_opcode"));

c_test!(core_node_execution, "core_node_test", fixture("node_slice"), fixture("node_locations"));

c_test!(
    core_not_execution,
    "core_not_test",
    fixture("not_slice"),
    fixture("not_guard_slice"),
    fixture("boolean_slice"),
    fixture("boolean_guard_slice")
);

c_test!(core_pid_gate, "core_pid_test");
c_test!(pid_execution, "core_pid_test", fixture("pid_slice"), fixture("fun_target"), fixture("fun_slice"));

c_test!(core_process_info_execution, "core_process_info_test", fixture("process_info_slice"));

c_test!(core_radix_test, "core_radix_test", fixture("radix_slice"));

c_test!(core_raise_execution, "core_raise_execution_test", fixture("raise_slice"));

c_test!(core_raise_trace_prepare, "core_raise_trace_test");

c_test!(core_raise_work, "core_raise_work_test", fixture("raise_slice"));

c_test!(native_record_metadata_test, "core_record_metadata_test", fixture("native_record_opcode"));

c_test!(core_setelement_execution, "core_setelement_test", fixture("setelement_slice"));

c_test!(shape_execution, "core_shape_test", fixture("shape_slice"));

c_test!(core_shape_proof, "core_shape_verify_test");

c_test!(system_limit_body_opcode_test, "core_system_limit_body_test", fixture("system_limit_body_opcode"));

c_test!(core_terms_atoms_lifetime, "core_terms_atoms_test");
c_test!(native_atom_binding, "core_terms_atoms_test", fixture("first_slice"));

c_test!(core_time_unit_test, "core_time_unit_test", fixture("time_unit_slice"));

c_test!(core_times_execution, "core_times_test", fixture("times_slice"));

c_test!(trace_jump_opcode_test, "core_trace_jump_test", fixture("system_limit_body_opcode"));

c_test!(trace_return_opcodes_test, "core_trace_return_test", fixture("system_limit_body_opcode"));

c_test!(core_tuple_list_execution, "core_tuple_list_test", fixture("tuple_list_slice"));

c_test!(core_type_predicates_execution, "core_type_predicates_test", fixture("type_predicates_slice"));
c_test!(
    type_predicate_oracle_execution,
    "core_type_predicates_test",
    fixture("type_predicates_slice"),
    generated("type-predicates.txt")
);

c_test!(core_unique_test, "core_unique_test", fixture("unique_slice"), fixture("order_slice"));

c_test!(core_work_runtime, "core_work_runtime_test", fixture("work_slice"));
c_test!(core_work_runtime_gate, "core_work_runtime_test");

c_test!(core_work_ledger, "core_work_test");

c_test!(core_world_lifetime, "core_world_test");
c_test!(
    stateful_world_execution,
    "core_world_test",
    fixture("async_slice"),
    fixture("fun_slice"),
    fixture("probe_a/probe"),
    fixture("probe_b/probe")
);
c_test!(world_execution, "core_world_test", fixture("async_slice"), fixture("fun_slice"), fixture("monitor_slice"));

c_test!(core_writable_init_gate, "core_writable_init_test");
c_test!(writable_init_execution, "core_writable_init_test", fixture("writable_init_slice"));
c_test!(writable_init_vectors, "core_writable_init_test", "--reference", fixture("writable_init_slice"));

c_test!(
    float_execution_test,
    "float_execution_test",
    source("libbeam/examples/hello_worker_http/float_sub_slice.beam"),
    source("libbeam/examples/hello_worker_http/float_load_slice.beam")
);

c_test!(gc_alias_reference_roots_test, "gc_roots_test", fixture("gc_roots"), "alias_reference");
c_test!(gc_binary_backing_roots_test, "gc_roots_test", fixture("gc_roots"), "binary_views");
c_test!(gc_closure_roots_test, "gc_roots_test", fixture("gc_roots"), "closures");
c_test!(gc_dictionary_roots_test, "gc_roots_test", fixture("gc_roots"), "dictionary");
c_test!(gc_hibernate_mfa_roots_test, "gc_roots_test", fixture("gc_roots"), "hibernate_mfa");
c_test!(gc_hibernate_zero_roots_test, "gc_roots_test", fixture("gc_roots"), "hibernate_zero");
c_test!(gc_mailbox_roots_test, "gc_roots_test", fixture("gc_roots"), "mailbox");
c_test!(gc_pending_exception_roots_test, "gc_roots_test", fixture("gc_roots"), "pending_exception");
c_test!(gc_register_stack_roots_test, "gc_roots_test", fixture("gc_roots"), "registers_stack");
c_test!(gc_timer_payload_roots_test, "gc_roots_test", fixture("gc_roots"), "timer_payload");

c_test!(match_string_test, "match_string_test", source("libbeam/examples/hello_worker_http/match_string_slice.beam"));

c_test!(opcode_profile_exclusions, "opcode_profile_test");

c_test!(platform_test, "platform_test");

c_test!(
    remote_append_execution_test,
    "remote_append_execution_test",
    source("libbeam/examples/hello_worker_http/remote_append_slice.beam")
);

c_test!(skip_bits_test, "skip_bits_test", source("libbeam/examples/hello_worker_http/skip_bits_slice.beam"));

// The host's signal handlers, mask, alternate stack and floating-point
// environment, and stdin's flags and terminal modes, are as libbeam found
// them after Engines and Isolates come and go.
// The fuzz targets replay their seed corpora, as their regression tests.
c_test!(
    beam_image_fuzz_corpus,
    "beam_image_fuzz",
    source("libbeam/tests/fuzz_corpus/beam_image/accepted_loop.beam"),
    source("libbeam/tests/fuzz_corpus/beam_image/runtime_invalid_pc.beam"),
    fixture("probe_a/probe"),
    fixture("probe_b/probe")
);
c_test!(
    isolate_boundary_fuzz_corpus,
    "isolate_boundary_fuzz",
    source("libbeam/tests/fuzz_corpus/isolate_boundary/all_operations"),
    source("libbeam/tests/fuzz_corpus/isolate_boundary/cross_pid_both_directions"),
    source("libbeam/tests/fuzz_corpus/isolate_boundary/interleaved_calls")
);

// The examples run.
c_test!(example_two_isolates, "two_isolates", fixture("probe_a/probe"), fixture("probe_b/probe"));
c_test!(example_engine_lifecycle, "engine_lifecycle");

// The committed atom tables append libbeam's atoms after OTP's.
c_test!(core_atom_table_test, "core_atom_table_test");

// Guest code can't cross the host boundary through catch, output, ports or
// native libraries.
c_test!(unix boundary_test, "boundary_test", fixture("boundary_slice"), libbeam_tests::program("boundary_library_probe"));
c_test!(unix host_signals_test, "host_signals_test", fixture("add_slice"));
c_test!(unix host_terminal_test, "host_terminal_test", fixture("add_slice"));

/// Runs `program` on `modules` and expects every marker in its output: the
/// fixture branches the program reports really ran.
fn evidence(program: &str, modules: &[&str], markers: &[&str]) {
    let args: Vec<_> = modules.iter().map(|module| fixture(module)).collect();
    let run = libbeam_tests::run_program(program, &args);
    assert!(run.success(), "{program} failed: {}", run.output());
    for marker in markers {
        assert!(run.stdout.contains(marker), "{program} didn't print {marker}: {}", run.output());
    }
}

macro_rules! evidence {
    ($($name:ident: $program:literal [$($module:literal),*] => [$($marker:literal),*];)*) => {
        $( #[test] fn $name() { evidence($program, &[$($module),*], &[$($marker),*]); } )*
    };
}

evidence! {
    evidence_core_flatmap: "core_flatmap_test" ["binary_slice"] => ["CORE_BINARY_ERROR_PAYLOAD_OK"];
    evidence_core_binary_transform: "core_binary_transform_test" ["binary_create_slice"] => ["CORE_BINARY_TRANSFORM_FIXTURE_OK"];
    evidence_core_binary_flow: "core_binary_flow_test" ["binary_flow_slice"] => ["CORE_BINARY_FLOW_FIXTURE_OK"];
    evidence_core_writable_init: "core_writable_init_test" ["writable_init_slice"] => ["CORE_WRITABLE_INIT_EXECUTION_OK", "CORE_WRITABLE_INIT_WORKER_OK"];
    evidence_core_binary_build: "core_binary_build_test" ["binary_construct_slice", "binary_control_slice"] => ["CORE_BINARY_BUILD_EXECUTION_OK", "native=2:integer:size"];
    evidence_core_binary_emit: "core_binary_emit_test" ["binary_create_slice", "binary_slice"] => ["CORE_BINARY_EMIT_FIXTURE_OK"];
    evidence_core_binary_size: "core_binary_size_test" ["binary_slice"] => ["CORE_BINARY_SIZE_EXECUTION_OK"];
    evidence_core_binary_vheap: "core_binary_vheap_test" ["binary_slice"] => ["CORE_BINARY_VHEAP_EXECUTION_OK"];
    evidence_core_exception: "core_exception_test" ["exception_slice"] => ["CORE_EXCEPTION_EXECUTION_OK"];
    evidence_core_binary: "core_binary_test" ["binary_slice", "first_slice", "code_peer"] => [
        "CORE_BINARY_EXECUTION_OK", "CORE_BINARY_RETIREMENT_OK", "CORE_WRITABLE_OK", "CORE_BINARY_BEGIN_OK",
        "CORE_BINARY_SHARED_EDGE_OK", "CORE_PRIVATE_APPEND_OK"];
}

/// libbeam's term, binary, flatmap and exception layouts, printed by the
/// same probe built against libbeam's headers and against the pinned OTP
/// flat 64-bit representation (BEAM_REFERENCE), are the same.
fn same_representation(kind: &str) {
    let core = libbeam_tests::run_program::<&str>(&format!("representation_{kind}_core"), &[]);
    let reference = libbeam_tests::run_program::<&str>(&format!("representation_{kind}_reference"), &[]);
    assert!(core.success(), "{}", core.output());
    assert!(reference.success(), "{}", reference.output());
    assert!(!core.stdout.is_empty());
    assert_eq!((core.stdout, core.stderr), (reference.stdout, reference.stderr));
}

#[test]
fn representation_term() {
    same_representation("term");
}

#[test]
fn representation_binary() {
    same_representation("binary");
}

#[test]
fn representation_flatmap() {
    same_representation("flatmap");
}

#[test]
fn representation_exception() {
    same_representation("exception");
}
