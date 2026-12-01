//! Compiles libbeam's C and C++ test programs (RFD0009) against the same
//! libbeam-sys build the Rust tests link, with its flags, into
//! `$OUT_DIR/programs`. Tests find them through `LIBBEAM_TEST_PROGRAMS`.
//!
//! The internal tests stay C programs: they call static inline functions and
//! macros from libbeam's private headers, and each runs in its own process,
//! so an `exit`, an `abort` or a changed environment touches only that test.
use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;

#[derive(Clone, Copy, PartialEq)]
enum Link {
    /// The C core (libbeam_core) only: tests of internals.
    Core,
    /// The C++ and C APIs on top of the core.
    Api,
    /// Nothing from libbeam: the program brings what it tests.
    Standalone,
    /// A shared library, not a program.
    Shared,
}

struct Program {
    name: &'static str,
    /// Relative to libbeam/.
    sources: &'static [&'static str],
    link: Link,
    defines: &'static [&'static str],
    /// Tests of POSIX mechanisms themselves (RFD0003): interposition, guard
    /// pages, signals, terminals, fork/exec and dlopen.
    posix: bool,
}

// One program a row: rustfmt would spread each over eight lines.
#[rustfmt::skip]
const PROGRAMS: &[Program] = &[
    Program { name: "api_batch_admission_test", sources: &["tests/api_batch_admission_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_binary_build_test", sources: &["tests/api_binary_build_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_capability_test", sources: &["tests/api_capability_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_engine_test", sources: &["tests/api_engine_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_literal_funs_test", sources: &["tests/api_literal_funs_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_memory_test", sources: &["tests/api_memory_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_send_test", sources: &["tests/api_send_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_settled_test", sources: &["tests/api_settled_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_work_test", sources: &["tests/api_work_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_world_test", sources: &["tests/api_world_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "api_writable_init_test", sources: &["tests/api_writable_init_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "append_inference_test", sources: &["examples/hello_worker_http/append_inference_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "bor_test", sources: &["examples/hello_worker_http/bor_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "c_api_native_test", sources: &["tests/c_api_native_test.c"], link: Link::Api, defines: &[], posix: false },
    Program { name: "c_api_test", sources: &["tests/c_api_test.c"], link: Link::Api, defines: &[], posix: false },
    Program { name: "callback_append_execution_test", sources: &["examples/hello_worker_http/append_inference_test.cpp"], link: Link::Api, defines: &["BEAM_CALLBACK_APPEND_FIXTURE"], posix: false },
    Program { name: "checked_list_test", sources: &["examples/hello_worker_http/checked_list_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "codec_test", sources: &["examples/hello_worker_http/codec_test.cpp"], link: Link::Standalone, defines: &[], posix: true },
    Program { name: "core_abs_test", sources: &["tests/core_abs_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_add_test", sources: &["tests/core_add_test.c"], link: Link::Core, defines: &[], posix: true },
    Program { name: "core_alloc_test", sources: &["tests/core_alloc_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_apply_test", sources: &["tests/core_apply_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_atom_list_test", sources: &["tests/core_atom_list_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_batch_admission_test", sources: &["tests/core_batch_admission_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_beam_image_test", sources: &["tests/core_beam_image_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_beam_program_test", sources: &["tests/core_beam_program_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_bif_work_test", sources: &["tests/core_bif_work_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_big_test", sources: &["tests/core_big_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_build_test", sources: &["tests/core_binary_build_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_emit_test", sources: &["tests/core_binary_emit_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_flow_test", sources: &["tests/core_binary_flow_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_size_test", sources: &["tests/core_binary_size_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_test", sources: &["tests/core_binary_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_transform_test", sources: &["tests/core_binary_transform_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_binary_vheap_test", sources: &["tests/core_binary_vheap_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_bit_copy_test", sources: &["tests/core_bit_copy_test.c"], link: Link::Core, defines: &[], posix: true },
    Program { name: "core_bit_segment_test", sources: &["tests/core_bit_segment_test.c"], link: Link::Core, defines: &[], posix: true },
    Program { name: "core_bit_size_test", sources: &["tests/core_bit_size_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_bit_writer_test", sources: &["tests/core_bit_writer_test.c"], link: Link::Core, defines: &[], posix: true },
    Program { name: "core_bs_match_equality_test", sources: &["tests/core_bs_match_equality_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_capability_test", sources: &["tests/core_capability_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_code_test", sources: &["tests/core_code_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_compare_test", sources: &["tests/core_compare_test.c"], link: Link::Core, defines: &[], posix: true },
    Program { name: "core_decimal_test", sources: &["tests/core_decimal_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_dict_test", sources: &["tests/core_dict_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_div_test", sources: &["tests/core_div_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_enabled_line_breakpoint_test", sources: &["tests/core_enabled_line_breakpoint_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_engine_test", sources: &["tests/core_engine_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_error2_test", sources: &["tests/core_error2_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_etf_arena_test", sources: &["tests/core_etf_arena_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_exception_test", sources: &["tests/core_exception_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_executor_test", sources: &["tests/core_executor_test.c"], link: Link::Core, defines: &[], posix: true },
    Program { name: "core_external_decode_test", sources: &["tests/core_external_decode_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_external_fun_test", sources: &["tests/core_external_fun_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_flatmap_test", sources: &["tests/core_flatmap_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_float_test", sources: &["tests/core_float_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_floor_test", sources: &["tests/core_floor_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_function_exported_test", sources: &["tests/core_function_exported_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_gc_bif_forms_test", sources: &["tests/core_gc_bif_forms_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_hamt_test", sources: &["tests/core_hamt_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_hash_test", sources: &["tests/core_hash_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_integer_predicate_test", sources: &["tests/core_integer_predicate_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_iolist_size_test", sources: &["tests/core_iolist_size_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_list_integer_test", sources: &["tests/core_list_integer_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_list_parts_test", sources: &["tests/core_list_parts_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_list_tuple_test", sources: &["tests/core_tuple_list_test.c"], link: Link::Core, defines: &["BEAM_TEST_LIST_INPUT=1"], posix: false },
    Program { name: "core_load_module_test", sources: &["tests/core_load_module_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_local_test", sources: &["tests/core_local_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_make_tuple_test", sources: &["tests/core_make_tuple_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_map_execution_test", sources: &["tests/core_map_execution_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_map_key_test", sources: &["tests/core_map_key_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_map_test", sources: &["tests/core_map_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_max_test", sources: &["tests/core_max_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_memory_test", sources: &["tests/core_memory_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_module_loaded_test", sources: &["tests/core_module_loaded_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_native_record_check_test", sources: &["tests/core_native_record_check_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_native_record_external_test", sources: &["tests/core_native_record_external_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_negate_test", sources: &["tests/core_negate_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_nif_opcode_test", sources: &["tests/core_nif_opcode_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_node_test", sources: &["tests/core_node_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_not_test", sources: &["tests/core_not_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_pid_test", sources: &["tests/core_pid_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_process_info_test", sources: &["tests/core_process_info_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_radix_test", sources: &["tests/core_radix_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_raise_execution_test", sources: &["tests/core_raise_execution_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_raise_trace_test", sources: &["tests/core_raise_trace_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_raise_work_test", sources: &["tests/core_raise_work_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_record_metadata_test", sources: &["tests/core_record_metadata_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_setelement_test", sources: &["tests/core_setelement_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_shape_test", sources: &["tests/core_shape_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_shape_verify_test", sources: &["tests/core_shape_verify_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_system_limit_body_test", sources: &["tests/core_system_limit_body_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_terms_atoms_test", sources: &["tests/core_terms_atoms_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_time_unit_test", sources: &["tests/core_time_unit_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_times_test", sources: &["tests/core_times_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_trace_jump_test", sources: &["tests/core_trace_jump_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_trace_return_test", sources: &["tests/core_trace_return_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_tuple_list_test", sources: &["tests/core_tuple_list_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_type_predicates_test", sources: &["tests/core_type_predicates_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_unique_test", sources: &["tests/core_unique_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_work_runtime_test", sources: &["tests/core_work_runtime_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_work_test", sources: &["tests/core_work_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_world_test", sources: &["tests/core_world_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "core_writable_init_test", sources: &["tests/core_writable_init_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "float_execution_test", sources: &["examples/hello_worker_http/float_execution_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "gc_roots_test", sources: &["tests/core_gc_roots_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "match_string_test", sources: &["examples/hello_worker_http/match_string_test.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "opcode_profile_test", sources: &["tests/opcode_profile_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "platform_test", sources: &["tests/platform_test.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "remote_append_execution_test", sources: &["examples/hello_worker_http/append_inference_test.cpp"], link: Link::Api, defines: &["BEAM_REMOTE_APPEND_FIXTURE"], posix: false },
    Program { name: "skip_bits_test", sources: &["examples/hello_worker_http/skip_bits_test.cpp"], link: Link::Api, defines: &[], posix: false },
    // Run by Rust tests rather than declared with c_test! alone.
    Program { name: "core_bit_writer_fallback_test", sources: &["core/bit_writer.c", "core/bit_copy.c", "core/binary.c", "core/alloc.c", "tests/core_bit_writer_test.c"], link: Link::Standalone, defines: &["DEBUG"], posix: true },
    Program { name: "run_beam", sources: &["examples/run_beam.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "two_isolates", sources: &["examples/two_isolates.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "engine_lifecycle", sources: &["examples/engine_lifecycle.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "bridge", sources: &["examples/hello_worker_http/bridge.cpp"], link: Link::Api, defines: &[], posix: true },
    Program { name: "boundary_test", sources: &["tests/boundary_test.cpp"], link: Link::Api, defines: &[], posix: true },
    Program { name: "host_signals_test", sources: &["tests/host_signals_test.cpp"], link: Link::Api, defines: &[], posix: true },
    Program { name: "host_terminal_test", sources: &["tests/host_terminal_test.cpp"], link: Link::Api, defines: &[], posix: true },
    Program { name: "boundary_library_probe", sources: &["tests/boundary_library_probe.c"], link: Link::Shared, defines: &[], posix: true },
    Program { name: "representation_term_core", sources: &["tests/representation/term_probe.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "representation_term_reference", sources: &["tests/representation/term_probe.c"], link: Link::Core, defines: &["BEAM_REFERENCE=1"], posix: false },
    Program { name: "representation_binary_core", sources: &["tests/representation/binary_probe.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "representation_binary_reference", sources: &["tests/representation/binary_probe.c"], link: Link::Core, defines: &["BEAM_REFERENCE=1"], posix: false },
    Program { name: "representation_flatmap_core", sources: &["tests/representation/flatmap_probe.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "representation_flatmap_reference", sources: &["tests/representation/flatmap_probe.c"], link: Link::Core, defines: &["BEAM_REFERENCE=1"], posix: false },
    Program { name: "representation_exception_core", sources: &["tests/representation/exception_probe.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "representation_exception_reference", sources: &["tests/representation/exception_probe.c"], link: Link::Core, defines: &["BEAM_REFERENCE=1"], posix: false },
    Program { name: "core_atom_table_test", sources: &["tests/core_atom_table_test.c"], link: Link::Standalone, defines: &[], posix: false },
    Program { name: "scheduler_bench", sources: &["../bench/scheduler/scheduler_bench.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "core_metadata_probe", sources: &["tests/core_metadata_probe.c"], link: Link::Core, defines: &[], posix: false },
    Program { name: "beam_image_fuzz", sources: &["tests/beam_image_fuzz.cpp", "tests/fuzz_replay.cpp"], link: Link::Api, defines: &[], posix: false },
    Program { name: "isolate_boundary_fuzz", sources: &["tests/isolate_boundary_fuzz.cpp", "tests/fuzz_replay.cpp"], link: Link::Api, defines: &[], posix: false },
];

fn main() {
    // libbeam/. Not canonicalized: on Windows that gives a verbatim `\\?\`
    // path, which clang-cl can't resolve includes against.
    let root = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap()).parent().unwrap().to_path_buf();
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let programs = out.join("programs");
    std::fs::create_dir_all(&programs).unwrap();
    println!("cargo:rustc-env=LIBBEAM_TEST_PROGRAMS={}", programs.display());
    for directory in ["tests", "examples", "include", "core", "generated", "../bench/scheduler"] {
        println!("cargo:rerun-if-changed={}", root.join(directory).display());
    }

    let library = PathBuf::from(dependency("LIB"));
    let windows = env::var("CARGO_CFG_TARGET_OS").unwrap() == "windows";
    let archive = |name: &str| library.join(if windows { format!("{name}.lib") } else { format!("lib{name}.a") });
    let (core, api) = (archive("libbeam_core"), archive("libbeam"));
    // A rebuilt libbeam must relink the programs.
    println!("cargo:rerun-if-changed={}", core.display());
    println!("cargo:rerun-if-changed={}", api.display());
    let zlib = env::var_os("DEP_LIBBEAM_ZLIB").map(PathBuf::from);
    let flags: Vec<String> = dependency("FLAGS").split_whitespace().map(String::from).collect();
    // Timing assertions mean nothing under a sanitizer; the tests skip them.
    let sanitized = flags.iter().any(|flag| flag.starts_with("-fsanitize"));
    println!("cargo:rustc-env=LIBBEAM_TEST_SANITIZED={}", u8::from(sanitized));
    // libbeam-sys links the sanitizer's runtime; the tests find it where the
    // compiler keeps it, which on macOS isn't on the loader's path.
    if let Some(runtime) = env::var_os("DEP_LIBBEAM_SANITIZER_RUNTIME") {
        let directory = PathBuf::from(runtime).parent().unwrap().display().to_string();
        println!("cargo:rustc-link-arg=-Wl,-rpath,{directory}");
    }

    let selected: Vec<&Program> = PROGRAMS.iter().filter(|program| !(windows && program.posix)).collect();
    let next = Mutex::new(selected.iter());
    let failures = Mutex::new(Vec::new());
    let workers = std::thread::available_parallelism().map_or(4, |n| n.get());
    std::thread::scope(|scope| {
        for _ in 0..workers {
            scope.spawn(|| {
                loop {
                    let Some(program) = next.lock().unwrap().next() else { break };
                    let built = std::panic::catch_unwind(|| {
                        build(program, &root, &out, &programs, &flags, &core, &api, zlib.as_deref(), windows)
                    });
                    if let Err(error) = built {
                        let message = error
                            .downcast_ref::<String>()
                            .cloned()
                            .or_else(|| error.downcast_ref::<&str>().map(|s| s.to_string()))
                            .unwrap_or_default();
                        failures.lock().unwrap().push(format!("{}: {message}", program.name));
                    }
                }
            });
        }
    });
    let failures = failures.into_inner().unwrap();
    if !failures.is_empty() {
        panic!("cannot build test programs:\n{}", failures.join("\n"));
    }
}

fn dependency(name: &str) -> String {
    env::var(format!("DEP_LIBBEAM_{name}")).unwrap_or_else(|_| panic!("libbeam-sys didn't export DEP_LIBBEAM_{name}"))
}

#[allow(clippy::too_many_arguments)]
fn build(
    program: &Program,
    root: &Path,
    out: &Path,
    programs: &Path,
    flags: &[String],
    core: &Path,
    api: &Path,
    zlib: Option<&Path>,
    windows: bool,
) {
    let cpp = program.sources.iter().any(|source| source.ends_with(".cpp"));
    let objects_dir = out.join("objects").join(program.name);
    std::fs::create_dir_all(&objects_dir).unwrap();
    let mut objects = Vec::new();
    for language_cpp in [false, true] {
        let sources: Vec<PathBuf> = program
            .sources
            .iter()
            .filter(|source| source.ends_with(".cpp") == language_cpp)
            .map(|source| root.join(source))
            .collect();
        if sources.is_empty() {
            continue;
        }
        let mut compile = configured(language_cpp, root, flags, program);
        compile.out_dir(&objects_dir).files(sources);
        objects.extend(compile.try_compile_intermediates().unwrap_or_else(|e| panic!("{e}")));
    }

    // The C++ driver links the C++ runtime that the API archive needs.
    let linker = configured(cpp || program.link == Link::Api, root, flags, program).get_compiler();
    let mut command: Command = linker.to_command();
    command.args(&objects);
    let suffix = if windows { ".exe" } else { "" };
    let target = match program.link {
        Link::Shared => programs.join(format!("{}.so", program.name)),
        _ => programs.join(format!("{}{suffix}", program.name)),
    };
    if windows {
        command.arg(format!("/Fe{}", target.display()));
    } else {
        command.arg("-o").arg(&target);
    }
    match program.link {
        Link::Api => {
            command.arg(api).arg(core);
        }
        Link::Core => {
            command.arg(core);
        }
        Link::Standalone => {}
        Link::Shared => {
            command.arg("-shared");
        }
    }
    if matches!(program.link, Link::Api | Link::Core | Link::Standalone) {
        if windows {
            if let Some(zlib) = zlib {
                command.arg(zlib.join("z.lib"));
            }
            if let Some(builtins) = env::var_os("DEP_LIBBEAM_COMPILER_RT") {
                command.arg(PathBuf::from(builtins).join("clang_rt.builtins-x86_64.lib"));
            }
        } else {
            match zlib {
                Some(zlib) => command.arg(zlib.join("libz.a")),
                None => command.arg("-lz"),
            };
            command.args(["-lm", "-lpthread"]);
            if env::var("CARGO_CFG_TARGET_OS").unwrap() == "linux" {
                command.arg("-ldl");
            }
        }
    }
    let output = command.output().unwrap_or_else(|e| panic!("cannot run the linker: {e}"));
    if !output.status.success() {
        panic!(
            "linking failed: {command:?}\n{}{}",
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
    }
}

/// A cc build with libbeam's flags and every include directory the tests use.
fn configured(cpp: bool, root: &Path, flags: &[String], program: &Program) -> cc::Build {
    let mut build = cc::Build::new();
    build.cargo_metadata(false).warnings(false).extra_warnings(false).cpp(cpp);
    build.std(if cpp { "c++17" } else { "c11" });
    if cpp && build.get_compiler().is_like_msvc() {
        build.flag("/Zc:__cplusplus").flag("/EHsc");
    }
    for flag in flags {
        build.flag(flag);
    }
    // As the library: release builds, benchmarks included, are -O2.
    if env::var("PROFILE").as_deref() == Ok("release") {
        build.opt_level(2);
    }
    for directory in ["include", "core", "generated/atoms", "generated/opcodes", "generated/representation", "tests"] {
        build.include(root.join(directory));
    }
    // The zlib libbeam compiles and links against.
    if let Ok(paths) = env::var("DEP_LIBBEAM_ZLIB_INCLUDE") {
        build.includes(paths.split(',').filter(|path| !path.is_empty()));
    }
    for define in program.defines {
        match define.split_once('=') {
            Some((name, value)) => build.define(name, value),
            None => build.define(define, None),
        };
    }
    build
}
