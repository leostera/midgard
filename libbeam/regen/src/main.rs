// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! regen writes everything libbeam generates from OTP and from its test
//! fixtures, which is committed so that building libbeam needs only a C
//! compiler (RFD0009). It is the only part of the build that runs Perl, OTP's
//! compiler or the network.
//!
//! ```text
//! cargo run -p libbeam-regen               # regenerate, after changing an input
//! cargo run -p libbeam-regen -- --check    # regenerate twice and diff, as CI does
//! cargo run -p libbeam-regen -- inventory  # print the BIF inventory as JSON
//! ```

/// Returns an error made of a formatted message. Defined before the modules
/// so that every one of them can use it.
macro_rules! bail {
    ($($arg:tt)*) => { return Err($crate::Error(format!($($arg)*))) };
}

mod atoms;
mod audit;
mod fixtures;
mod inventory;
mod opcodes;
mod otp;
mod preloaded;
mod representation;
mod text;
mod tools;
mod transform;

use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};

#[derive(Debug)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

pub type Result<T> = std::result::Result<T, Error>;

/// The OTP pin, relative to the repository.
const PIN: &str = "libbeam/regen/otp.toml";

/// Directories regen owns entirely: a file in them that regen doesn't write is stale.
const OWNED: [&str; 2] = ["libbeam/generated", fixtures::CONVENTIONAL_OUTDIR];

/// Generated files by repository-relative path, with `/` separators.
type Outputs = BTreeMap<String, Vec<u8>>;

/// The repository root. Not canonicalized: on Windows that gives a verbatim
/// `\\?\` path, which erl doesn't take.
pub fn repository() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR"))
        .ancestors()
        .nth(2)
        .expect("libbeam/regen is inside the repository")
        .to_path_buf()
}

pub fn read(path: &Path) -> Result<Vec<u8>> {
    fs::read(path).map_err(|e| Error(format!("cannot read {}: {e}", path.display())))
}

fn read_string(path: &Path) -> Result<String> {
    String::from_utf8(read(path)?).map_err(|_| Error(format!("{} is not UTF-8", path.display())))
}

fn write(path: &Path, bytes: &[u8]) -> Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| Error(format!("cannot create {}: {e}", parent.display())))?;
    }
    fs::write(path, bytes).map_err(|e| Error(format!("cannot write {}: {e}", path.display())))
}

pub fn sha256_hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes).iter().map(|byte| format!("{byte:02x}")).collect()
}

enum Mode {
    Write,
    Check,
    Inventory,
}

const USAGE: &str = "usage: cargo run -p libbeam-regen [-- --check | -- inventory]";

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mode = match args.iter().map(String::as_str).collect::<Vec<_>>()[..] {
        [] => Mode::Write,
        ["--check"] => Mode::Check,
        ["inventory"] => Mode::Inventory,
        ["--help" | "-h"] => {
            println!("{USAGE}");
            return ExitCode::SUCCESS;
        }
        _ => {
            eprintln!("{USAGE}");
            return ExitCode::from(2);
        }
    };
    match run(mode) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(error) => {
            eprintln!("regen: {error}");
            ExitCode::FAILURE
        }
    }
}

fn run(mode: Mode) -> Result<bool> {
    let repo = repository();
    let pin = otp::Pin::read(&repo.join(PIN))?;
    let cache =
        std::env::var_os("CARGO_TARGET_DIR").map_or_else(|| repo.join("target"), PathBuf::from).join("libbeam-regen");
    let otp = otp::sources(&pin.source, &cache)?;

    if let Mode::Inventory = mode {
        let report = inventory::audit(&otp, &repo, &repo.join(inventory::REQUEST))?;
        println!("{}", serde_json::to_string_pretty(&report).expect("JSON values serialize"));
        return Ok(true);
    }

    let compiler = otp::compiler_version()?;
    if compiler != pin.compiler.version {
        bail!(
            "the erl on the PATH has compiler {compiler}, but the committed fixtures are compiled by {} ({PIN})",
            pin.compiler.version
        );
    }

    let failures = audit::against_otp(&otp, &repo)?;
    if !failures.is_empty() {
        for failure in &failures {
            eprintln!("regen: {failure}");
        }
        return Ok(false);
    }

    let scratch = tempfile::tempdir().map_err(|e| Error(format!("cannot create a scratch directory: {e}")))?;
    let first = generate(&repo, &otp, &scratch.path().join("first"))?;
    match mode {
        Mode::Write => {
            apply(&repo, &first)?;
            Ok(true)
        }
        Mode::Check => {
            let second = generate(&repo, &otp, &scratch.path().join("second"))?;
            let mut problems = differences(&first, &second, "the two runs disagree");
            problems.extend(differences(&first, &tree(&repo, &first)?, "the tree differs"));
            for problem in &problems {
                eprintln!("regen: {problem}");
            }
            if problems.is_empty() {
                println!("regen: {} generated files match", first.len());
            } else {
                eprintln!("regen: run `cargo run -p libbeam-regen` and commit what it writes");
            }
            Ok(problems.is_empty())
        }
        Mode::Inventory => unreachable!("handled above"),
    }
}

/// Everything regen writes, generated into `scratch` from the repository and OTP.
fn generate(repo: &Path, otp: &Path, scratch: &Path) -> Result<Outputs> {
    let mut outputs = Outputs::new();
    let mut put = |path: &str, bytes: Vec<u8>| outputs.insert(path.to_string(), bytes);

    let atoms = scratch.join("atoms");
    fs::create_dir_all(&atoms).map_err(|e| Error(format!("cannot create {}: {e}", atoms.display())))?;
    tools::run(
        Command::new("perl")
            .arg(repo.join("libbeam/tools/otp/make_tables"))
            .arg("-src")
            .arg(&atoms)
            .arg("-include")
            .arg(&atoms)
            .arg(repo.join("libbeam/core/otp/atom.names"))
            .arg(repo.join("libbeam/core/otp/bif.tab")),
        "make_tables",
    )?;
    let projected = atoms::project(
        read_string(&atoms.join("erl_atom_table.c"))?,
        read_string(&atoms.join("erl_atom_table.h"))?,
        &read_string(&atoms.join("erl_bif_table.h"))?,
    )?;
    put("libbeam/generated/atoms/beam_atoms_generated.inc", projected.source.into_bytes());
    put("libbeam/generated/atoms/beam_atoms_generated.h", projected.header.into_bytes());
    put("libbeam/generated/atoms/beam_bif_ids_generated.h", projected.bif_ids.into_bytes());

    let opcodes = scratch.join("opcodes");
    fs::create_dir_all(&opcodes).map_err(|e| Error(format!("cannot create {}: {e}", opcodes.display())))?;
    tools::run(
        Command::new("perl")
            .current_dir(repo.join("libbeam/core/otp/opcodes"))
            .env("LANG", "C")
            .arg(repo.join("libbeam/tools/otp/beam_makeops"))
            .args(opcodes::MAKEOPS_FLAGS)
            .arg("-outdir")
            .arg(&opcodes)
            .arg("-emulator")
            .args(opcodes::MAKEOPS_INPUTS),
        "beam_makeops",
    )?;
    let written: Vec<(&str, Vec<u8>)> =
        opcodes::MAKEOPS_OUTPUTS.iter().map(|name| Ok((*name, read(&opcodes.join(name))?))).collect::<Result<_>>()?;
    let beam_opcodes_c = read_string(&opcodes.join("beam_opcodes.c"))?;
    put("libbeam/generated/opcodes/beam_opcodes_generated.h", written[1].1.clone());
    put("libbeam/generated/opcodes/beam_opcodes_generated.inc", opcodes::tables(&beam_opcodes_c)?.into_bytes());
    put(
        "libbeam/generated/opcodes/beam_transform_generated.inc",
        format!("{}{}", transform::NOTICE, transform::project(&beam_opcodes_c)?).into_bytes(),
    );
    put("libbeam/generated/opcodes/outputs.json", opcodes::digests(&written).into_bytes());

    let otp_text = |path: &str| -> Result<String> { Ok(String::from_utf8_lossy(&read(&otp.join(path))?).into_owned()) };
    let (term, binary, bits, map, error) = (
        otp_text("erts/emulator/beam/erl_term.h")?,
        otp_text("erts/emulator/beam/erl_binary.h")?,
        otp_text("erts/emulator/beam/erl_bits.h")?,
        otp_text("erts/emulator/beam/erl_map.h")?,
        otp_text("erts/emulator/beam/error.h")?,
    );
    let core_exception = read_string(&repo.join("libbeam/core/exception.h"))?;
    let inputs = representation::Inputs {
        term: &term,
        binary: &binary,
        bits: &bits,
        map: &map,
        error: &error,
        core_exception: &core_exception,
    };
    for (name, text) in representation::headers(&inputs)? {
        put(&format!("libbeam/generated/representation/{name}"), text.into_bytes());
    }

    let erlang = otp_text("erts/preloaded/src/erlang.erl")?;
    let out = scratch.join("out");
    let preloaded_source = scratch.join("preloaded/erlang.erl");
    let time_source = scratch.join("time/pinned_time_reference.erl");
    write(&preloaded_source, preloaded::extract(&erlang)?.as_bytes())?;
    write(&time_source, preloaded::pinned_time_reference(&erlang)?.as_bytes())?;
    let jobs = fixtures::jobs(repo)?;
    let mut compiles: Vec<fixtures::Compile> =
        jobs.erlc.into_iter().map(|job| fixtures::Compile { outdir: out.join(&job.outdir), ..job }).collect();
    compiles.push(fixtures::Compile { source: preloaded_source, outdir: scratch.join("preloaded"), flags: Vec::new() });
    compiles.push(fixtures::Compile {
        source: time_source,
        outdir: out.join(fixtures::CONVENTIONAL_OUTDIR),
        flags: Vec::new(),
    });
    fixtures::compile(&compiles, scratch)?;
    for job in &jobs.escript {
        fixtures::escript(repo, job, &out)?;
    }
    let beam = read(&scratch.join("preloaded/erlang.beam"))?;
    put("libbeam/generated/atoms/beam_preloaded_generated.inc", preloaded::embed(&beam)?.into_bytes());

    for path in files(&out)? {
        let relative = path.strip_prefix(&out).expect("under out").to_string_lossy().replace('\\', "/");
        let bytes = read(&path)?;
        if outputs.insert(relative.clone(), bytes).is_some() {
            bail!("two generators write {relative}");
        }
    }
    Ok(outputs)
}

fn files(directory: &Path) -> Result<Vec<PathBuf>> {
    let mut result = Vec::new();
    if !directory.exists() {
        return Ok(result);
    }
    let entries = fs::read_dir(directory).map_err(|e| Error(format!("cannot list {}: {e}", directory.display())))?;
    for entry in entries {
        let path = entry.map_err(|e| Error(format!("cannot list {}: {e}", directory.display())))?.path();
        if path.is_dir() {
            result.extend(files(&path)?);
        } else {
            result.push(path);
        }
    }
    result.sort();
    Ok(result)
}

/// What the tree holds now: every path in `outputs` that exists, and every
/// file in the directories regen owns.
fn tree(repo: &Path, outputs: &Outputs) -> Result<Outputs> {
    let mut paths: BTreeSet<String> = outputs.keys().cloned().collect();
    for owned in OWNED {
        for path in files(&repo.join(owned))? {
            paths.insert(path.strip_prefix(repo).expect("inside").to_string_lossy().replace('\\', "/"));
        }
    }
    let mut current = Outputs::new();
    for path in paths {
        if let Ok(bytes) = fs::read(repo.join(&path)) {
            current.insert(path, bytes);
        }
    }
    Ok(current)
}

fn differences(expected: &Outputs, actual: &Outputs, context: &str) -> Vec<String> {
    let mut problems = Vec::new();
    for (path, bytes) in expected {
        match actual.get(path) {
            None => problems.push(format!("{context}: {path} is missing")),
            Some(other) if other != bytes => problems.push(format!("{context}: {path} differs")),
            Some(_) => {}
        }
    }
    for path in actual.keys().filter(|path| !expected.contains_key(*path)) {
        problems.push(format!("{context}: {path} is not generated"));
    }
    problems
}

/// Writes what changed and deletes stale files in the owned directories.
fn apply(repo: &Path, outputs: &Outputs) -> Result<()> {
    let current = tree(repo, outputs)?;
    let (mut written, mut removed) = (0, 0);
    for (path, bytes) in outputs {
        if current.get(path) != Some(bytes) {
            write(&repo.join(path), bytes)?;
            println!("regen: wrote {path}");
            written += 1;
        }
    }
    for path in current.keys().filter(|path| !outputs.contains_key(*path)) {
        fs::remove_file(repo.join(path)).map_err(|e| Error(format!("cannot remove {path}: {e}")))?;
        println!("regen: removed {path}");
        removed += 1;
    }
    println!("regen: {} generated files, {written} written, {removed} removed", outputs.len());
    Ok(())
}
