// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! `cargo run --release -p libbeam-dist -- DIR` writes what a C or C++ host
//! needs to link libbeam, in libbeam RFD0004's layout:
//!
//! ```text
//! DIR/include/libbeam/   libbeam.h, engine.hpp
//! DIR/lib/               the static archives, zlib's included
//! DIR/lib/link.txt       one line per library, in link order:
//!                        static=NAME for an archive in lib/, dylib=NAME for a system one
//! ```
//!
//! The archives are the ones libbeam-sys built for this command's profile.
use std::path::{Path, PathBuf};
use std::process::ExitCode;

// Only build.rs needs libbeam-sys, for where it put the archives; Cargo gives
// that only to crates that depend on it.
use libbeam_sys as _;

const INCLUDE: &str = env!("LIBBEAM_DIST_INCLUDE");
const LIB: &str = env!("LIBBEAM_DIST_LIB");
const ZLIB: &str = env!("LIBBEAM_DIST_ZLIB");
const COMPILER_RT: &str = env!("LIBBEAM_DIST_COMPILER_RT");
const TARGET_OS: &str = env!("LIBBEAM_DIST_TARGET_OS");

/// A static archive to copy into lib/, and the name a linker takes.
struct Archive {
    from: PathBuf,
    name: &'static str,
}

fn archive_file(name: &str) -> String {
    if TARGET_OS == "windows" { format!("{name}.lib") } else { format!("lib{name}.a") }
}

fn archives() -> Vec<Archive> {
    let mut archives = vec![
        Archive { from: Path::new(LIB).join(archive_file("libbeam")), name: "libbeam" },
        Archive { from: Path::new(LIB).join(archive_file("libbeam_core")), name: "libbeam_core" },
        Archive { from: Path::new(ZLIB).join(archive_file("z")), name: "z" },
    ];
    if TARGET_OS == "windows" {
        let name = "clang_rt.builtins-x86_64";
        archives.push(Archive { from: Path::new(COMPILER_RT).join(archive_file(name)), name });
    }
    archives
}

/// System libraries, after the archives.
fn system_libraries() -> &'static [&'static str] {
    match TARGET_OS {
        "windows" => &[],
        "macos" | "ios" => &["m", "pthread", "c++"],
        _ => &["m", "pthread", "stdc++"],
    }
}

fn copy(from: &Path, to: &Path) -> Result<(), String> {
    std::fs::copy(from, to).map(drop).map_err(|e| format!("cannot copy {} to {}: {e}", from.display(), to.display()))
}

fn write(directory: &Path) -> Result<(), String> {
    let include = directory.join("include/libbeam");
    let lib = directory.join("lib");
    for path in [&include, &lib] {
        std::fs::create_dir_all(path).map_err(|e| format!("cannot create {}: {e}", path.display()))?;
    }
    let headers = Path::new(INCLUDE).join("libbeam");
    let mut entries: Vec<PathBuf> = std::fs::read_dir(&headers)
        .map_err(|e| format!("cannot read {}: {e}", headers.display()))?
        .map(|entry| entry.map(|entry| entry.path()).map_err(|e| e.to_string()))
        .collect::<Result<_, _>>()?;
    entries.sort();
    for header in entries.iter().filter(|path| path.extension().is_some_and(|ext| ext == "h" || ext == "hpp")) {
        copy(header, &include.join(header.file_name().unwrap()))?;
    }
    let mut link = String::new();
    for archive in archives() {
        copy(&archive.from, &lib.join(archive.from.file_name().unwrap()))?;
        link.push_str(&format!("static={}\n", archive.name));
    }
    for library in system_libraries() {
        link.push_str(&format!("dylib={library}\n"));
    }
    let path = lib.join("link.txt");
    std::fs::write(&path, link).map_err(|e| format!("cannot write {}: {e}", path.display()))
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let [directory] = args.as_slice() else {
        eprintln!("usage: libbeam-dist DIR");
        return ExitCode::from(2);
    };
    match write(Path::new(directory)) {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("libbeam-dist: {message}");
            ExitCode::FAILURE
        }
    }
}
