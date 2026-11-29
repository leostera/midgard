// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! The pinned OTP: its sources, fetched once and verified by SHA-256, and the
//! compiler version every committed `.beam` records.

use crate::{Error, Result, sha256_hex, tools};
use serde::Deserialize;
use std::fs;
use std::path::{Component, Path, PathBuf};
use std::process::Command;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Pin {
    pub source: Source,
    pub compiler: Compiler,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Source {
    pub commit: String,
    pub url: String,
    pub sha256: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Compiler {
    /// The `compiler` application's version, which erlc writes into every .beam.
    pub version: String,
}

impl Pin {
    pub fn read(path: &Path) -> Result<Pin> {
        let text = fs::read_to_string(path).map_err(|e| Error(format!("cannot read {}: {e}", path.display())))?;
        let pin: Pin = toml::from_str(&text).map_err(|e| Error(format!("{}: {e}", path.display())))?;
        let commit = &pin.source.commit;
        if commit.len() != 40 || !commit.bytes().all(|b| b.is_ascii_hexdigit()) {
            bail!("{}: source.commit must be a full commit hash", path.display());
        }
        if !pin.source.url.contains(commit.as_str()) {
            bail!("{}: source.url must name source.commit", path.display());
        }
        Ok(pin)
    }
}

/// OTP's source tree at the pinned commit, under `cache`, fetched with curl
/// the first time and verified against the pinned SHA-256.
pub fn sources(pin: &Source, cache: &Path) -> Result<PathBuf> {
    let tree = cache.join(format!("otp-{}", pin.commit));
    let complete = tree.join(".libbeam-regen-complete");
    if complete.is_file() {
        return Ok(tree);
    }
    fs::create_dir_all(cache).map_err(|e| Error(format!("cannot create {}: {e}", cache.display())))?;
    let archive = cache.join(format!("otp-{}.tar.gz", pin.commit));
    if !archive.is_file() || sha256_hex(&crate::read(&archive)?) != pin.sha256 {
        eprintln!("regen: fetching {}", pin.url);
        let partial = archive.with_extension("partial");
        tools::run(
            Command::new("curl").args(["-fsSL", "--retry", "3", "-o"]).arg(&partial).arg(&pin.url),
            "curl",
        )?;
        let digest = sha256_hex(&crate::read(&partial)?);
        if digest != pin.sha256 {
            bail!("{} has SHA-256 {digest}, not the pinned {}", pin.url, pin.sha256);
        }
        fs::rename(&partial, &archive).map_err(|e| Error(format!("cannot keep {}: {e}", archive.display())))?;
    }

    let unpacking = cache.join(format!("otp-{}.unpacking", pin.commit));
    let _ = fs::remove_dir_all(&unpacking);
    let _ = fs::remove_dir_all(&tree);
    unpack(&archive, &unpacking)?;
    fs::write(unpacking.join(".libbeam-regen-complete"), &pin.commit)
        .and_then(|_| fs::rename(&unpacking, &tree))
        .map_err(|e| Error(format!("cannot finish {}: {e}", tree.display())))?;
    Ok(tree)
}

/// Unpacks GitHub's archive without its top-level `otp-COMMIT/` directory.
fn unpack(archive: &Path, into: &Path) -> Result<()> {
    let file = fs::File::open(archive).map_err(|e| Error(format!("cannot open {}: {e}", archive.display())))?;
    let mut tar = tar::Archive::new(flate2::read::GzDecoder::new(file));
    let failed = |e: std::io::Error| Error(format!("cannot unpack {}: {e}", archive.display()));
    for entry in tar.entries().map_err(failed)? {
        let mut entry = entry.map_err(failed)?;
        if entry.header().entry_type() == tar::EntryType::XGlobalHeader {
            continue;
        }
        let path = entry.path().map_err(failed)?.into_owned();
        let inside: PathBuf = path.components().skip(1).collect();
        if inside.as_os_str().is_empty() {
            continue;
        }
        if inside.components().any(|c| !matches!(c, Component::Normal(_))) {
            bail!("{} holds an unsafe path: {}", archive.display(), path.display());
        }
        let target = into.join(&inside);
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent).map_err(failed)?;
        }
        entry.unpack(&target).map_err(failed)?;
    }
    Ok(())
}

/// The version of the `compiler` application the `erl` on the PATH runs.
pub fn compiler_version() -> Result<String> {
    let output = tools::run(
        Command::new("erl").args([
            "-noshell",
            "-eval",
            "application:load(compiler), {ok, V} = application:get_key(compiler, vsn), io:put_chars(V), halt().",
        ]),
        "erl",
    )?;
    Ok(String::from_utf8_lossy(&output.stdout).trim().to_string())
}
