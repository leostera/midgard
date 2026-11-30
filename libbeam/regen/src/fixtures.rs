// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! The compiled fixtures libbeam's tests read, as libbeam/tests/fixtures.toml
//! describes them.

use crate::{Error, Result, tools};
use serde::Deserialize;
use std::collections::BTreeSet;
use std::fmt::Write as _;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

pub const MANIFEST: &str = "libbeam/tests/fixtures.toml";
/// Where every source directly in it compiles to, unless the manifest lists it.
pub const SOURCES: &str = "libbeam/tests/fixtures";
pub const CONVENTIONAL_OUTDIR: &str = "libbeam/tests/generated";

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Manifest {
    #[serde(default)]
    erlc: Vec<ErlcJob>,
    #[serde(default)]
    escript: Vec<EscriptJob>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct ErlcJob {
    srcs: Vec<String>,
    outdir: String,
    #[serde(default)]
    flags: Vec<String>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct EscriptJob {
    pub script: String,
    #[serde(default)]
    pub args: Vec<String>,
    pub out: String,
    #[serde(default)]
    pub extra: Vec<String>,
}

/// One source for `erlc +deterministic`; paths are absolute.
pub struct Compile {
    pub source: PathBuf,
    pub outdir: PathBuf,
    pub flags: Vec<String>,
}

pub struct Jobs {
    /// Output directories are relative to the repository.
    pub erlc: Vec<Compile>,
    pub escript: Vec<EscriptJob>,
}

pub fn jobs(repo: &Path) -> Result<Jobs> {
    let path = repo.join(MANIFEST);
    let text = fs::read_to_string(&path).map_err(|e| Error(format!("cannot read {MANIFEST}: {e}")))?;
    let manifest: Manifest = toml::from_str(&text).map_err(|e| Error(format!("{MANIFEST}: {e}")))?;
    let listed: BTreeSet<&str> = manifest.erlc.iter().flat_map(|job| job.srcs.iter().map(String::as_str)).collect();

    let mut erlc = Vec::new();
    let mut conventional = Vec::new();
    let directory = repo.join(SOURCES);
    for entry in fs::read_dir(&directory).map_err(|e| Error(format!("cannot list {SOURCES}: {e}")))? {
        let path = entry.map_err(|e| Error(format!("cannot list {SOURCES}: {e}")))?.path();
        let compiled = matches!(path.extension().and_then(|e| e.to_str()), Some("erl" | "S"));
        let name = path.file_name().and_then(|n| n.to_str()).unwrap_or_default();
        if path.is_file() && compiled && !listed.contains(format!("{SOURCES}/{name}").as_str()) {
            conventional.push(path);
        }
    }
    conventional.sort();
    for source in conventional {
        erlc.push(Compile { source, outdir: CONVENTIONAL_OUTDIR.into(), flags: Vec::new() });
    }
    for job in manifest.erlc {
        for source in &job.srcs {
            let path = repo.join(source);
            if !path.is_file() {
                bail!("{MANIFEST}: no such source: {source}");
            }
            erlc.push(Compile { source: path, outdir: job.outdir.clone().into(), flags: job.flags.clone() });
        }
    }
    Ok(Jobs { erlc, escript: manifest.escript })
}

/// erlc's command-line options as `compile:file/2` options.
fn options(flags: &[String]) -> Result<String> {
    let mut options = Vec::new();
    for flag in flags {
        if let Some(define) = flag.strip_prefix("-D") {
            options.push(match define.split_once('=') {
                Some((name, value)) => format!("{{d,'{name}',{value}}}"),
                None => format!("{{d,'{define}'}}"),
            });
        } else if let Some(term) = flag.strip_prefix('+') {
            options.push(term.to_string());
        } else {
            bail!("unsupported erlc flag in {MANIFEST}: {flag}");
        }
    }
    Ok(format!("[{}]", options.join(",")))
}

fn erlang_string(path: &Path) -> String {
    let text = path.to_string_lossy();
    format!("\"{}\"", text.replace('\\', "\\\\").replace('"', "\\\""))
}

/// Compiles `jobs` in one Erlang VM, the way `erlc +deterministic` would.
const DRIVER: &str = r#"%% regen's fixture compiler: every job in one VM, in parallel.
main([Jobs]) ->
    {ok, Terms} = file:consult(Jobs),
    Monitors = [spawn_monitor(fun() -> exit(compile(Job)) end) || Job <- Terms],
    Failures = [F || {_, Ref} <- Monitors, F <- [wait(Ref)], F =/= ok],
    [io:format(standard_error, "~ts~n", [F]) || F <- Failures],
    halt(case Failures of [] -> 0; _ -> 1 end).

wait(Ref) ->
    receive
        {'DOWN', Ref, process, _, ok} -> ok;
        {'DOWN', Ref, process, _, {failed, Text}} -> Text;
        {'DOWN', Ref, process, _, Crash} -> io_lib:format("~p", [Crash])
    end.

compile({Source, OutDir, Options}) ->
    ok = filelib:ensure_path(OutDir),
    Asm = [from_asm || filename:extension(Source) =:= ".S"],
    case compile:file(Source, [deterministic, {outdir, OutDir}, return_errors | Asm ++ Options]) of
        {ok, _} -> ok;
        {ok, _, _} -> ok;
        {error, Errors, _} -> {failed, io_lib:format("~ts: ~p", [Source, Errors])};
        error -> {failed, io_lib:format("~ts: failed", [Source])}
    end.
"#;

pub fn compile(jobs: &[Compile], scratch: &Path) -> Result<()> {
    let mut terms = String::new();
    for job in jobs {
        writeln!(
            terms,
            "{{{}, {}, {}}}.",
            erlang_string(&job.source),
            erlang_string(&job.outdir),
            options(&job.flags)?
        )
        .expect("writing to a string");
    }
    let driver = scratch.join("compile.escript");
    let list = scratch.join("compile.terms");
    fs::write(&driver, DRIVER)
        .and_then(|_| fs::write(&list, terms))
        .map_err(|e| Error(format!("cannot write the compile jobs: {e}")))?;
    tools::run(Command::new("escript").arg(&driver).arg(&list), "the fixture compiler")?;
    Ok(())
}

/// Runs one escript job, writing its output under `out`.
pub fn escript(repo: &Path, job: &EscriptJob, out: &Path) -> Result<()> {
    let target = out.join(&job.out);
    if let Some(parent) = target.parent() {
        fs::create_dir_all(parent).map_err(|e| Error(format!("cannot create {}: {e}", parent.display())))?;
    }
    tools::run(
        Command::new("escript")
            .current_dir(repo)
            .arg(repo.join(&job.script))
            .args(&job.args)
            .arg(&target)
            .args(&job.extra),
        &job.script,
    )?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn erlc_flags_become_compile_options() {
        assert_eq!(
            options(&["-DOP=ceil".into(), "+no_line_info".into(), "-DTEST".into()]).unwrap(),
            "[{d,'OP',ceil},no_line_info,{d,'TEST'}]"
        );
        assert!(options(&["-o".into()]).is_err());
    }

    #[test]
    fn the_manifest_names_existing_sources() {
        let jobs = jobs(&crate::repository()).unwrap();
        assert!(jobs.erlc.len() > 300);
        let outputs: BTreeSet<PathBuf> =
            jobs.erlc.iter().map(|job| job.outdir.join(job.source.file_stem().unwrap())).collect();
        assert_eq!(outputs.len(), jobs.erlc.len(), "two fixtures compile to the same file");
    }
}
