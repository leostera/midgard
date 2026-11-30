//! Compiles libbeam (RFD0009): the C core in `core/` with the tables
//! `libbeam-regen` writes to `generated/`, then the C++ and C APIs in `src/`.
//! It never generates anything; a missing generated file is an error that
//! names the command that writes it.
//!
//! - `LIBBEAM_STRICT=1` (set by the repository's `.cargo/config.toml`) turns
//!   warnings into errors, so a newer compiler elsewhere only warns.
//! - `LIBBEAM_SANITIZE=undefined|thread` instruments the C and C++.
//!
//! Dependents read `DEP_LIBBEAM_INCLUDE` (the public headers), `DEP_LIBBEAM_CORE`
//! (the core's sources and internal headers), `DEP_LIBBEAM_GENERATED`,
//! `DEP_LIBBEAM_LIB` (the directory holding the two archives),
//! `DEP_LIBBEAM_ZLIB` (the directory holding libz-sys's static zlib),
//! `DEP_LIBBEAM_ZLIB_INCLUDE` (its headers, comma-separated),
//! `DEP_LIBBEAM_COMPILER_RT` (Windows only), `DEP_LIBBEAM_FLAGS` (the
//! warning, sanitizer and optimization flags above, separated by spaces) and,
//! when sanitizing, `DEP_LIBBEAM_SANITIZER_RUNTIME` (the sanitizer's shared
//! runtime, which libbeam-sys links into everything that links it), so test
//! programs build the way the library does.
use std::env;
use std::fs;
use std::path::{Path, PathBuf};

const GENERATED: &[&str] = &[
    "generated/atoms/beam_atoms_generated.h",
    "generated/atoms/beam_atoms_generated.inc",
    "generated/atoms/beam_bif_ids_generated.h",
    "generated/atoms/beam_preloaded_generated.inc",
    "generated/opcodes/beam_opcodes_generated.h",
    "generated/opcodes/beam_opcodes_generated.inc",
    "generated/opcodes/beam_transform_generated.inc",
];

fn main() {
    let root = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").unwrap());
    for variable in ["LIBBEAM_STRICT", "LIBBEAM_SANITIZE"] {
        println!("cargo:rerun-if-env-changed={variable}");
    }
    for directory in ["core", "src", "include", "generated"] {
        println!("cargo:rerun-if-changed={}", root.join(directory).display());
    }
    for file in GENERATED {
        if !root.join(file).is_file() {
            panic!("libbeam/{file} is missing: `cargo run -p libbeam-regen` writes it");
        }
    }

    // First, so the runtime precedes libstdc++ and libc: on Linux its
    // interceptors, pthread_create's among them, only work from there.
    // Unless rustc instruments the Rust too (-Zsanitizer) and links its own.
    let rust_sanitized =
        |sanitizer: &str| env::var("CARGO_CFG_SANITIZE").is_ok_and(|cfg| cfg.split(',').any(|s| s == sanitizer));
    if sanitizer().as_deref() == Some("thread")
        && !rust_sanitized("thread")
        && env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("linux")
    {
        println!(
            "cargo:warning=TSan on Linux misreads Rust's own synchronization unless rustc instruments it too: \
             RUSTFLAGS=-Zsanitizer=thread cargo +nightly test -Zbuild-std --target x86_64-unknown-linux-gnu --tests"
        );
    }
    if let Some(sanitizer) = sanitizer().filter(|sanitizer| !rust_sanitized(sanitizer)) {
        let runtime = sanitizer_runtime(&cc::Build::new().get_compiler(), &sanitizer);
        // libtsan.so -> tsan, libclang_rt.tsan_osx_dynamic.dylib -> clang_rt.tsan_osx_dynamic
        let file = runtime.file_name().unwrap().to_str().unwrap();
        let name = file.strip_prefix("lib").unwrap().trim_end_matches(".so").trim_end_matches(".dylib");
        println!("cargo:rustc-link-search=native={}", runtime.parent().unwrap().display());
        println!("cargo:rustc-link-lib=dylib={name}");
        println!("cargo:sanitizer_runtime={}", runtime.display());
    }

    let mut core = build(&root);
    core.std("c11");
    core.includes([root.join("core"), root.join("generated/atoms"), root.join("generated/opcodes")]);
    core.files(sources(&root.join("core"), "c"));
    core.compile("libbeam_core");

    let mut api = build(&root);
    api.cpp(true).std("c++17");
    // clang-cl: the real __cplusplus, and C++ exceptions, which cc leaves off.
    if api.get_compiler().is_like_msvc() {
        api.flag("/Zc:__cplusplus").flag("/EHsc");
    }
    api.includes([
        root.join("include"),
        root.join("core"),
        root.join("generated/atoms"),
        root.join("generated/opcodes"),
    ]);
    api.files(sources(&root.join("src"), "cpp"));
    api.compile("libbeam");

    let target = env::var("CARGO_CFG_TARGET_OS").unwrap();
    if target == "windows" {
        let builtins = compiler_rt(&api);
        println!("cargo:rustc-link-search=native={}", builtins.display());
        println!("cargo:rustc-link-lib=static=clang_rt.builtins-x86_64");
        println!("cargo:compiler_rt={}", builtins.display());
    } else {
        println!("cargo:rustc-link-lib=m");
        println!("cargo:rustc-link-lib=pthread");
    }

    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    let mut shared = flags(&api.get_compiler());
    if release() {
        shared.push(if api.get_compiler().is_like_msvc() { "/DNDEBUG" } else { "-DNDEBUG" }.into());
    }
    println!("cargo:flags={}", shared.join(" "));
    println!("cargo:include={}", root.join("include").display());
    println!("cargo:core={}", root.join("core").display());
    println!("cargo:generated={}", root.join("generated").display());
    println!("cargo:lib={}", out.display());
    // libz-sys's static zlib, so C programs link the zlib Rust links.
    if let Some(root) = env::var_os("DEP_Z_ROOT") {
        println!("cargo:zlib={}", PathBuf::from(root).join("lib").display());
    }
    println!("cargo:zlib_include={}", env::var("DEP_Z_INCLUDE").unwrap_or_default());
}

/// A build with libbeam's flags: the same for the core and the API.
fn build(root: &Path) -> cc::Build {
    let mut build = cc::Build::new();
    build.warnings(false).extra_warnings(false);
    for flag in flags(&build.get_compiler()) {
        build.flag(flag);
    }
    // Release builds are -O2 without assertions.
    if release() {
        build.opt_level(2).define("NDEBUG", None);
    }
    build.include(root.join("include"));
    // The headers of the zlib it links: Windows has no system zlib, and
    // elsewhere the system's may be another version.
    if let Ok(paths) = env::var("DEP_Z_INCLUDE") {
        build.includes(paths.split(',').filter(|path| !path.is_empty()));
    }
    build
}

fn release() -> bool {
    env::var("PROFILE").as_deref() == Ok("release")
}

/// Warnings and sanitizer flags for a compiler, shared with libbeam-tests.
fn flags(compiler: &cc::Tool) -> Vec<String> {
    let strict = env::var("LIBBEAM_STRICT").as_deref() == Ok("1");
    let mut flags = Vec::new();
    if compiler.is_like_msvc() {
        // clang-cl reads -Wall as -Weverything; pass Clang's meaning.
        flags.extend(["/clang:-Wall", "-Wextra"].map(String::from));
        if strict {
            flags.push("-Werror".into());
        }
    } else {
        flags.extend(["-Wall", "-Wextra"].map(String::from));
        if strict {
            flags.push("-Werror".into());
        }
        // GCC's misleading-indentation heuristic fires on the generated
        // one-line dispatch macros (`if(c) goto x; Goto(*I);`); Clang's doesn't.
        if compiler.is_like_gnu() && !compiler.is_like_clang() {
            flags.push("-Wno-misleading-indentation".into());
        }
    }
    match sanitizer().as_deref() {
        Some("undefined") => flags.extend(["-fsanitize=undefined", "-fno-sanitize-recover=all"].map(String::from)),
        Some("thread") => flags.push("-fsanitize=thread".into()),
        _ => {}
    }
    flags
}

/// `LIBBEAM_SANITIZE`, if set: `undefined` or `thread`.
fn sanitizer() -> Option<String> {
    match env::var("LIBBEAM_SANITIZE").as_deref() {
        Ok("") | Err(_) => None,
        Ok(sanitizer @ ("undefined" | "thread")) => Some(sanitizer.to_owned()),
        Ok(other) => panic!("LIBBEAM_SANITIZE={other}: expected undefined or thread"),
    }
}

/// The shared runtime of a sanitizer, which the compiler links for itself but
/// rustc, linking with -nodefaultlibs, does not: Clang's on macOS and Linux,
/// or GCC's.
fn sanitizer_runtime(compiler: &cc::Tool, sanitizer: &str) -> PathBuf {
    let arch = env::var("CARGO_CFG_TARGET_ARCH").unwrap();
    let candidates = match sanitizer {
        "undefined" => [
            "libclang_rt.ubsan_osx_dynamic.dylib".to_owned(),
            format!("libclang_rt.ubsan_standalone-{arch}.so"),
            "libclang_rt.ubsan_standalone.so".to_owned(),
            "libubsan.so".to_owned(),
        ],
        _ => [
            "libclang_rt.tsan_osx_dynamic.dylib".to_owned(),
            format!("libclang_rt.tsan-{arch}.so"),
            "libclang_rt.tsan.so".to_owned(),
            "libtsan.so".to_owned(),
        ],
    };
    for candidate in &candidates {
        let output = compiler.to_command().arg(format!("-print-file-name={candidate}")).output();
        let Ok(output) = output else { continue };
        // A compiler that doesn't have the file prints its name back.
        let path = PathBuf::from(String::from_utf8_lossy(&output.stdout).trim());
        if path.is_absolute() && path.is_file() {
            return path;
        }
    }
    panic!("LIBBEAM_SANITIZE={sanitizer}: {} has none of {}", compiler.path().display(), candidates.join(", "));
}

/// Every `.extension` file directly in `directory`, in a stable order.
fn sources(directory: &Path, extension: &str) -> Vec<PathBuf> {
    let mut files: Vec<PathBuf> = fs::read_dir(directory)
        .unwrap_or_else(|error| panic!("cannot read {}: {error}", directory.display()))
        .map(|entry| entry.unwrap().path())
        .filter(|path| path.extension().is_some_and(|found| found == extension))
        .collect();
    files.sort();
    files
}

/// clang-cl doesn't link compiler-rt, which holds the 128-bit division
/// helpers (__udivti3, __umodti3) that big.c's unsigned __int128 needs. Find
/// the newest Windows builtins in the LLVM installation the compiler is from.
fn compiler_rt(build: &cc::Build) -> PathBuf {
    let compiler = build.get_compiler();
    let program = compiler.path();
    let found = if program.is_absolute() {
        Some(program.to_path_buf())
    } else {
        env::var_os("PATH").and_then(|path| {
            env::split_paths(&path)
                .flat_map(|directory| [directory.join(program), directory.join(program).with_extension("exe")])
                .find(|candidate| candidate.is_file())
        })
    };
    let llvm = found
        .and_then(|path| path.parent()?.parent().map(Path::to_path_buf))
        .unwrap_or_else(|| panic!("cannot find {} on PATH to locate LLVM", program.display()));
    let clang = llvm.join("lib").join("clang");
    let mut versions: Vec<PathBuf> = fs::read_dir(&clang)
        .unwrap_or_else(|error| panic!("cannot find LLVM's clang runtime in {}: {error}", clang.display()))
        .map(|entry| entry.unwrap().path())
        .collect();
    versions.sort();
    versions
        .into_iter()
        .rev()
        .map(|version| version.join("lib").join("windows"))
        .find(|directory| directory.join("clang_rt.builtins-x86_64.lib").is_file())
        .unwrap_or_else(|| panic!("no clang_rt.builtins-x86_64.lib under {}", clang.display()))
}
