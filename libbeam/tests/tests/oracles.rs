// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Tests whose expectations come from OTP itself, run from the PATH: the
//! reference modules' own assertions, native output compared row by row with
//! OTP's, and OTP's view of the fixtures' metadata.

use libbeam_tests::{Run, code_path, erl, escript, fixture, run_program, selected_lines, source};
use std::ffi::OsString;

fn path_of(directory: &tempfile::TempDir) -> OsString {
    directory.path().as_os_str().to_owned()
}

fn expect_success(what: &str, run: &Run) {
    assert!(run.success(), "{what} failed: {}", run.output());
}

/// How a reference module runs.
enum Mode {
    /// `-s Module run`: the module asserts and halts on mismatch.
    Run,
    /// `Module:run(Vectors)` over a vector file.
    Vectors(&'static str),
    /// `run`, then `execution`.
    Trace,
}

/// Runs `module` with exactly `modules` on the code path; its own
/// assertions decide.
fn reference(module: &str, mode: Mode, modules: &[&str]) -> Run {
    let directory = code_path(modules);
    let mut args: Vec<OsString> = ["-noshell", "-noinput", "-pa"].map(OsString::from).to_vec();
    args.push(path_of(&directory));
    match mode {
        Mode::Vectors(vectors) => {
            args.push("-eval".into());
            args.push(format!("[Path]=init:get_plain_arguments(),{module}:run(Path),halt().").into());
            args.push("-extra".into());
            args.push(source(vectors).into());
        }
        Mode::Run | Mode::Trace => {
            args.extend(["-s", module, "run"].map(OsString::from));
            if matches!(mode, Mode::Trace) {
                args.extend(["-s", module, "execution"].map(OsString::from));
            }
            args.extend(["-s", "init", "stop"].map(OsString::from));
        }
    }
    let run = erl(&args);
    expect_success(module, &run);
    run
}

macro_rules! references {
    ($($name:ident: $module:literal $mode:expr, [$($fixture:literal),* $(,)?];)*) => {
        $( #[test] fn $name() { reference($module, $mode, &[$($fixture),*]); } )*
    };
}

use Mode::{Run as R, Trace, Vectors};

references! {
    abs_reference: "abs_reference" R, ["abs_slice", "abs_reference"];
    apply_reference: "apply_reference" R, ["apply_host", "apply_target", "apply_reference"];
    atom_list_reference: "atom_list_reference" R, ["atom_list_slice", "atom_list_reference"];
    atom_predicate_reference: "atom_predicate_reference" R, ["atom_predicate_slice", "atom_predicate_literals", "atom_predicate_reference"];
    binary_list_reference: "binary_list_reference" R, ["binary_list_reference"];
    binary_predicate_reference: "binary_predicate_reference" R, ["binary_predicate_slice", "binary_predicate_literals", "binary_predicate_reference"];
    bit_size_reference: "bit_size_reference" R, ["bit_size_slice", "bit_size_guard_slice", "bit_size_reference"];
    dict_reference: "dict_reference" R, ["dict_slice", "dict_locations", "dict_reference"];
    div_reference: "div_reference" Vectors("libbeam/tests/fixtures/div_vectors.txt"), ["div_slice", "div_reference"];
    error2_reference: "error2_reference" R, ["error2_slice", "error2_reference"];
    etf_arena_reference: "etf_arena_reference" R, ["etf_arena_reference"];
    external_reference: "external_reference" R, ["external_slice", "external_reference"];
    floor_reference: "floor_reference" R, ["floor_slice", "floor_reference"];
    function_exported_reference: "function_exported_reference" R, ["function_exported_slice", "function_exported_reference", "apply_target"];
    gc_collect_reference: "gc_collect_reference" R, ["gc_collect_reference", "gc_collect_slice"];
    group_leader_reference: "group_leader_reference" R, ["group_leader_reference", "group_leader_slice"];
    integer_predicate_reference: "integer_predicate_reference" R, ["integer_predicate_slice", "integer_predicate_literals", "integer_predicate_reference"];
    iolist_size_reference: "iolist_size_reference" R, ["iolist_size_reference", "iolist_size_slice"];
    list_integer_reference: "list_integer_reference" R, ["list_integer_slice", "list_integer_reference"];
    list_parts_reference: "list_parts_reference" R, ["list_parts_slice", "list_parts_reference"];
    list_predicate_reference: "list_predicate_reference" R, ["list_predicate_slice", "list_predicate_literals", "list_predicate_reference"];
    list_tuple_reference: "list_tuple_reference" R, ["list_tuple_slice", "list_tuple_reference"];
    make_tuple_reference: "make_tuple_reference" R, ["make_tuple_slice", "make_tuple_reference"];
    map_key_reference: "map_key_reference" R, ["map_key_slice", "map_key_reference"];
    max_reference: "max_reference" R, ["max_slice", "max_reference"];
    min_reference: "min_reference" R, ["min_slice", "min_reference"];
    module_loaded_reference: "module_loaded_reference" R, ["module_loaded_slice", "module_loaded_reference", "apply_target"];
    monitor_reference: "monitor_reference" R, ["monitor_reference", "monitor_slice", "group_leader_slice"];
    negate_reference: "negate_reference" R, ["negate_slice", "negate_reference", "positive_guard_slice"];
    node_reference: "node_reference" R, ["node_slice", "node_locations", "node_reference"];
    not_reference: "not_reference" R, ["not_slice", "not_guard_slice", "not_reference", "boolean_slice", "boolean_guard_slice"];
    process_flag_reference: "process_flag_reference" R, ["process_flag_reference", "process_flag_slice"];
    process_info_reference: "process_info_reference" R, ["process_info_slice", "process_info_reference"];
    raise_trace_reference: "raise_trace_reference" Trace, ["raise_trace_reference", "raise_slice"];
    rem_reference: "rem_reference" Vectors("libbeam/tests/fixtures/div_vectors.txt"), ["rem_slice", "rem_reference"];
    send_reference: "send_reference" R, ["send_reference", "send_slice"];
    setelement_reference: "setelement_reference" R, ["setelement_slice", "setelement_reference"];
    times_reference: "times_reference" R, ["times_slice", "times_reference"];
    tuple_list_reference: "tuple_list_reference" R, ["tuple_list_slice", "tuple_list_reference"];
    unique_reference: "unique_reference" R, ["unique_slice", "unique_reference", "order_slice"];
}

/// OTP's installed behaviour at the time-unit edges, including the pinned
/// source's equal-unit quirk libbeam keeps.
#[test]
fn time_unit_edge_reference() {
    let run =
        reference("time_unit_reference", R, &["time_unit_slice", "time_unit_reference", "pinned_time_reference"]);
    assert!(run.stdout.contains("pinned_equal_unit_quirk=true"), "{}", run.output());
}

/// fun_slice's monitored failures, compiled without line information, reply
/// under OTP as they do under libbeam.
#[test]
fn monitor_trace_reference() {
    let directory = code_path(&["no_line_info/fun_slice"]);
    let mut args: Vec<OsString> = ["-noshell", "-noinput", "-pa"].map(OsString::from).to_vec();
    args.push(path_of(&directory));
    args.push("-eval".into());
    args.push(
        "lists:foreach(fun(F)-> <<\"monitored reply\">> = apply(fun_slice,F,[<<\"monitored reply\">>]) end,\
         [monitored_error,monitored_error_info,monitored_bif_error,monitored_error_call,monitored_empty_info]),\
         io:format(\"MONITOR_TRACE_REFERENCE_OK~n\"),halt()."
            .into(),
    );
    let run = erl(&args);
    expect_success("monitor trace reference", &run);
    assert_eq!(run.stdout, "MONITOR_TRACE_REFERENCE_OK\n");
}

/// A native program's `--reference` rows against a reference module's.
struct Comparison {
    reference_module: &'static str,
    reference_function: &'static str,
    program: &'static str,
    flag: &'static str,
    rows: usize,
    /// Passed to the program, and on the reference's code path.
    fixtures: &'static [&'static str],
    /// On the reference's code path only.
    support: &'static [&'static str],
}

fn reference_rows(test: &Comparison, function: &str) -> Run {
    let mut modules = vec![test.reference_module];
    modules.extend(test.fixtures);
    modules.extend(test.support);
    let directory = code_path(&modules);
    let mut args: Vec<OsString> = ["-noshell", "-noinput", "-pa"].map(OsString::from).to_vec();
    args.push(path_of(&directory));
    args.push("-eval".into());
    args.push(format!("{}:{function}(),halt().", test.reference_module).into());
    erl(&args)
}

fn native_rows(test: &Comparison, with_flag: bool) -> Run {
    let mut args: Vec<OsString> = Vec::new();
    if with_flag {
        args.push(test.flag.into());
    }
    args.extend(test.fixtures.iter().map(|module| fixture(module).into_os_string()));
    run_program(test.program, &args)
}

/// Runs both and compares; returns (native, reference) for case-specific checks.
fn compare(test: &Comparison) -> (Vec<String>, Vec<String>) {
    let native = native_rows(test, true);
    let reference = reference_rows(test, test.reference_function);
    expect_success(test.program, &native);
    expect_success(test.reference_module, &reference);
    assert!(native.stderr.is_empty(), "{}", native.stderr);
    assert!(reference.stderr.is_empty(), "{}", reference.stderr);
    let actual: Vec<String> = native.stdout.lines().map(String::from).collect();
    let expected: Vec<String> = reference.stdout.lines().map(String::from).collect();
    assert_eq!(actual.len(), test.rows, "native rows");
    assert_eq!(expected.len(), test.rows, "reference rows");
    (actual, expected)
}

fn same_rows(test: &Comparison) {
    let (actual, expected) = compare(test);
    assert_eq!(actual, expected);
}

/// `#[cfg(unix)] name: ...` declares a comparison whose program is POSIX only.
macro_rules! comparisons {
    ($($(#[$cfg:meta])? $name:ident: $module:literal $function:literal, $program:literal $flag:literal, $rows:literal, [$($fixture:literal),*] $(+ [$($support:literal),*])?;)*) => {
        $(
            #[test]
            $(#[$cfg])?
            fn $name() {
                same_rows(&Comparison {
                    reference_module: $module,
                    reference_function: $function,
                    program: $program,
                    flag: $flag,
                    rows: $rows,
                    fixtures: &[$($fixture),*],
                    support: &[$($($support),*)?],
                });
            }
        )*
    };
}

comparisons! {
    time_unit_reference: "time_unit_reference" "vectors", "core_time_unit_test" "--reference", 2535, ["time_unit_slice"] + ["pinned_time_reference"];
    hash_reference: "hash_reference" "run", "core_hash_test" "--reference", 1071, ["hash_slice"];
    radix_reference: "radix_reference" "run", "core_radix_test" "--reference", 1085, ["radix_slice"];
    #[cfg(unix)] bit_writer_oracle_test: "bit_writer_reference" "run", "core_bit_writer_test" "--reference", 1070, [];
    #[cfg(unix)] bit_segment_oracle_test: "bit_writer_reference" "segments", "core_bit_segment_test" "--reference", 840, [];
    bit_alias_oracle_test: "bit_writer_reference" "aliases", "core_binary_test" "--alias-reference", 514, ["binary_slice"];
    binary_error_oracle_test: "binary_error_reference" "run", "core_flatmap_test" "--reference", 5, ["binary_slice"];
    writable_init_oracle_test: "writable_init_reference" "run", "core_writable_init_test" "--reference", 9, ["writable_init_slice"];
    exception_oracle_test: "exception_reference" "run", "core_exception_test" "--reference", 4, ["exception_slice"];
}

/// The word-at-a-time writer's fallback, built without its fast paths, agrees
/// with OTP too, and passes its own component tests.
#[test]
#[cfg(unix)]
fn bit_writer_fallback_oracle_test() {
    let test = Comparison {
        reference_module: "bit_writer_reference",
        reference_function: "run",
        program: "core_bit_writer_fallback_test",
        flag: "--reference",
        rows: 1070,
        fixtures: &[],
        support: &[],
    };
    same_rows(&test);
    expect_success("fallback components", &run_program::<&str>(test.program, &[]));
}

const BINARY_BUILD: Comparison = Comparison {
    reference_module: "binary_construct_reference",
    reference_function: "run",
    program: "core_binary_build_test",
    flag: "--reference",
    rows: 683,
    fixtures: &["binary_construct_slice", "binary_control_slice"],
    support: &[],
};

/// Construction rows match; where OTP's error order depends on the
/// installed emulator, libbeam keeps the pinned interpreter's order.
#[test]
fn binary_build_oracle_test() {
    same_rows(&BINARY_BUILD);
    let ordering = reference_rows(&BINARY_BUILD, "ordering");
    expect_success("binary_construct_reference:ordering", &ordering);
    let order: Vec<&str> = ordering.stdout.lines().chain(ordering.stderr.lines()).collect();
    assert_eq!(order.len(), 1, "{}", ordering.output());
    assert!(order[0] == "1:utf8:type" || order[0] == "2:integer:size", "{}", order[0]);
    let execution = native_rows(&BINARY_BUILD, false);
    expect_success("binary build execution", &execution);
    let output = format!("{}{}", execution.stdout, execution.stderr);
    assert!(output.contains("CORE_BINARY_BUILD_EXECUTION_OK"), "{output}");
    assert!(output.contains("native=2:integer:size"), "{output}");
}

/// The pinned interpreter defers UTF-8 validation; an installed JIT can find
/// the UTF-8 failure first. That one row may differ, and isn't normalised.
#[test]
fn binary_size_oracle_test() {
    let test = Comparison {
        reference_module: "binary_size_reference",
        reference_function: "run",
        program: "core_binary_size_test",
        flag: "--reference",
        rows: 11,
        fixtures: &[],
        support: &[],
    };
    let (actual, expected) = compare(&test);
    assert_eq!(actual[0], "utf8:badarg:2:integer:size");
    assert!(expected[0] == actual[0] || expected[0] == "utf8:badarg:1:utf8:type", "{}", expected[0]);
    assert_eq!(actual[1..], expected[1..]);
}

/// Characterises the installed OTP's floats without claiming parity with
/// the pinned source.
#[test]
fn numeric_reference_test() {
    let run = escript(&[
        source("libbeam/tests/fixtures/numeric_conversion_reference.escript"),
        source("libbeam/tests/fixtures/float-vectors.txt"),
    ]);
    expect_success("numeric reference", &run);
    let report = regex::Regex::new(
        r"(?m)^NUMERIC_REFERENCE_CHARACTERIZATION otp=(\S+) erts=(\S+) float_vectors=(\d+) float_differences=(\d+) rounding_vectors_per_mode=(\d+) rounding_modes_passed=(\d+)$",
    )
    .unwrap();
    let fields = report.captures(&run.stdout).unwrap_or_else(|| panic!("no report: {}", run.output()));
    let number = |i: usize| fields[i].parse::<u64>().unwrap();
    assert_eq!(number(3), 3979);
    assert!(number(4) <= 3979);
    assert_eq!(number(5), 751);
    assert_eq!(number(6), 4);
    if number(4) != 0 {
        assert!(run.stdout.contains("INSTALLED_FLOAT_DIFFERENCE_FIRST"), "{}", run.output());
    }
}

fn escript_reference(script: &str, module: &str, expected: &str) {
    let run = escript(&[source(script), fixture(module)]);
    expect_success(script, &run);
    assert_eq!(run.stdout, expected);
    assert!(run.stderr.is_empty(), "{}", run.stderr);
}

/// Under OTP, boundary_slice's ordinary catch, nested `after` and reraise
/// give what libbeam gives (boundary_test). Only these: its capability and
/// resource probes never run on OTP, which is a reference, not a backend.
#[test]
fn boundary_exception_reference() {
    let directory = code_path(&["boundary_slice"]);
    let mut args: Vec<OsString> = ["-noshell", "-pa"].map(OsString::from).to_vec();
    args.push(path_of(&directory));
    args.push("-eval".into());
    args.push(
        "io:format(\"~s~n~s~n~s~n\", [boundary_slice:ordinary(<<\"opaque\">>), \
         boundary_slice:nested_after(<<>>), boundary_slice:reraised(<<\"reason\">>)]), halt()."
            .into(),
    );
    let run = erl(&args);
    expect_success("boundary exception reference", &run);
    assert_eq!(run.stdout, "ok\nok\nok\n");
}

/// OTP keeps all ten GC-root fixtures' results.
#[test]
fn gc_roots_reference_test() {
    escript_reference("libbeam/tests/fixtures/gc_roots_reference.escript", "gc_roots", "GC_REFERENCE_OK roots=10\n");
}

/// OTP runs all twelve process-effect contracts.
#[test]
fn process_contracts_reference_test() {
    escript_reference(
        "libbeam/tests/fixtures/process_contracts_reference.escript",
        "process_contracts",
        "PROCESS_REFERENCE_OK cases=12\n",
    );
}

const METADATA_MODULES: [&str; 8] = [
    "first_slice",
    "code_large",
    "local_slice",
    "compare_slice",
    "decimal_slice",
    "add_slice",
    "shape_slice",
    "binary_slice",
];

fn metadata_reference() -> Run {
    let directory = code_path(&METADATA_MODULES);
    let run = escript(&[
        source("libbeam/tests/fixtures/metadata_reference.escript").into_os_string(),
        fixture("first_slice").into_os_string(),
        path_of(&directory),
    ]);
    expect_success("metadata reference", &run);
    run
}

/// libbeam's BEAM reader decodes the same file-local names as beam_lib, and
/// the same Code header and code bytes as the file holds.
#[test]
fn metadata_names_match_otp() {
    let reference = metadata_reference();
    let native = run_program("core_metadata_probe", &[fixture("first_slice")]);
    expect_success("core_metadata_probe", &native);
    let prefixes = ["ATOM ", "IMPORT_NAME ", "EXPORT_NAME "];
    let expected = selected_lines(&reference.stdout, &prefixes);
    assert!(!expected.is_empty());
    assert_eq!(selected_lines(&native.stdout, &prefixes), expected);
    assert!(reference.stdout.contains("REFERENCE_SEMANTICS_OK not_libbeam_execution=true"));
    assert!(reference.stdout.contains("REFERENCE_BINARY_OK not_libbeam_execution=true"));
}

/// module_info(md5) under libbeam is OTP's.
#[test]
fn metadata_module_md5_matches_otp() {
    let execution = run_program("core_code_test", &[fixture("first_slice"), fixture("code_peer")]);
    let reference = metadata_reference();
    expect_success("core_code_test", &execution);
    let native = selected_lines(&execution.stdout, &["CORE_MODULE_MD5 "]);
    let otp = selected_lines(&reference.stdout, &["REFERENCE_MODULE_MD5 "]);
    assert_eq!(native.len(), 1);
    assert_eq!(otp.len(), 1);
    assert_eq!(native[0]["CORE_MODULE_MD5 ".len()..], otp[0]["REFERENCE_MODULE_MD5 ".len()..].to_lowercase());
    assert!(execution.stdout.contains("CORE_CODE_EXECUTION_OK"));
    assert!(execution.stdout.contains("CORE_LINKED_CODE_OK"));
}

/// libbeam finds the same function boundaries as OTP's disassembler.
#[test]
fn metadata_function_boundaries_match_otp() {
    for module in ["first_slice", "binary_slice", "probe_a/probe", "probe_b/probe"] {
        let beam = fixture(module);
        let native = run_program("core_beam_program_test", &[&beam]);
        // Passing bytes keeps beam_lib from atomizing a long path.
        let reference = erl(&[
            OsString::from("-noshell"),
            "-noinput".into(),
            "-eval".into(),
            "[Path]=init:get_plain_arguments(),{ok,Beam}=file:read_file(Path),{beam_file,_,_,_,_,Fs}=beam_disasm:file(Beam),\
             lists:foreach(fun({function,F,A,_,_})->io:format(\"FUNCTION ~ts/~B~n\",[atom_to_binary(F,utf8),A]) end,Fs),halt()."
                .into(),
            "-extra".into(),
            beam.into_os_string(),
        ]);
        expect_success(module, &native);
        expect_success(module, &reference);
        let expected = selected_lines(&reference.stdout, &["FUNCTION "]);
        assert!(!expected.is_empty());
        assert_eq!(selected_lines(&native.stdout, &["FUNCTION "]), expected, "{module}");
    }
}


/// audit_preloaded_dependencies.escript fails on a parse error instead of
/// reporting what it parsed.
#[test]
fn preloaded_audit_parse_errors_are_not_partial_success() {
    let directory = tempfile::tempdir().unwrap();
    let module = directory.path().join("audit_fixture.erl");
    std::fs::write(&module, "-module(audit_fixture).\nf( -> invalid.\n").unwrap();
    let run = escript(&[source("libbeam/tools/audit_preloaded_dependencies.escript"), module]);
    assert!(!run.success(), "{}", run.output());
    assert!(run.stderr.contains("source_parse_errors"), "{}", run.output());
    assert!(run.stdout.is_empty(), "{}", run.stdout);
}

/// audit_bif_lowering.escript records how OTP's compiler lowers each
/// function as a body, dynamic, guard and predicate call, and an operator
/// send.
#[test]
fn bif_lowering_records_body_dynamic_guard_predicate_and_send() {
    let directory = tempfile::tempdir().unwrap();
    let inventory = directory.path().join("inventory.json");
    std::fs::write(
        &inventory,
        r#"{"entries":[{"function":"+","arity":1},{"function":"is_pid","arity":1},{"function":"halt","arity":0},{"function":"send","arity":2}]}"#,
    )
    .unwrap();
    let run = escript(&[
        source("libbeam/tools/audit_bif_lowering.escript"),
        inventory,
        directory.path().join("output"),
    ]);
    expect_success("audit_bif_lowering.escript", &run);
    let report: serde_json::Value = serde_json::from_str(&run.stdout).unwrap();
    let mut counts = std::collections::BTreeMap::new();
    let mut sent = false;
    for row in report["entries"].as_array().unwrap() {
        let form = row["form"].as_str().unwrap();
        *counts.entry(form).or_insert(0) += 1;
        let instructions = row["instructions"].as_array().unwrap();
        assert!(!instructions.is_empty());
        if form == "operator" {
            assert!(instructions.contains(&serde_json::json!("send")));
            sent = true;
        }
    }
    assert_eq!(counts.get("body"), Some(&4));
    assert_eq!(counts.get("dynamic"), Some(&4));
    assert_eq!(counts.get("guard"), Some(&2));
    assert_eq!(counts.get("predicate_test"), Some(&1));
    assert!(sent);
}

/// The numeric vectors the oracles read are the reviewed ones: inputs
/// computed independently, not answers recorded from libbeam.
#[test]
fn independent_numeric_vectors_are_the_reviewed_ones() {
    use sha2::{Digest, Sha256};
    for (name, rows, digest) in [
        ("float-vectors.txt", 3979, "a979f14eb8661adf92580663bd5656b6bad5015f94a015bc25c623d45e2d1e2c"),
        ("div_vectors.txt", 363, "b39727bf99b90a5619fe1ab4676ede5fa05bb5b9e86b8cb9e7cf8e5a4fb633a5"),
    ] {
        let bytes = std::fs::read(source(&format!("libbeam/tests/fixtures/{name}"))).unwrap();
        assert_eq!(bytes.iter().filter(|&&byte| byte == b'\n').count(), rows, "{name}");
        let actual: String = Sha256::digest(&bytes).iter().map(|byte| format!("{byte:02x}")).collect();
        assert_eq!(actual, digest, "{name}");
    }
}
