//! `midgard pack` (RFD0007): turns a compiled Mix, rebar3 or Gleam project
//! into an artifact, without compiling anything and without Elixir unless
//! the project is Elixir.
//!
//! The build tool has already compiled the project. Packing reads its
//! `.app` and BEAM files, resolves the closure into Elixir and OTP, strips
//! every module to the chunks that run, and writes `manifest.json` and
//! `modules/`. The caller then loads the result into libbeam to check it.

pub mod app;
pub mod beam;
pub mod closure;
pub mod etf;
pub mod project;

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use serde_json::{Value, json};

use crate::artifact::{self, ArtifactError};
use crate::config::WorkerSettings;
use crate::engine::DeployPlan;
use crate::manifest::{Manifest, ManifestError, Protocol};
use crate::names::{ModuleName, Sha256};
use beam::Beam;
use closure::Closure;
use project::{Kind, Project, ProjectOptions, Toolchain, ToolchainOptions};

#[derive(Debug, thiserror::Error)]
pub enum PackError {
    #[error("{0}")]
    Project(String),
    #[error("{0}")]
    Toolchain(String),
    #[error("{0}")]
    Closure(String),
    #[error("{0}")]
    Entrypoint(String),
    #[error("{path}: {message}")]
    Beam { path: PathBuf, message: String },
    #[error("{path}: {source}")]
    Io { path: PathBuf, source: std::io::Error },
    #[error("the written artifact doesn't read back: {0}")]
    Artifact(#[from] ArtifactError),
    #[error("the manifest doesn't check: {0}")]
    Manifest(#[from] ManifestError),
}

pub(crate) fn closure_error(message: impl Into<String>) -> PackError {
    PackError::Closure(message.into())
}

#[derive(Debug, Clone, Default)]
pub struct PackOptions {
    pub project: ProjectOptions,
    pub toolchain: ToolchainOptions,
    /// The entry module, as an Elixir alias or an Erlang atom. Defaults to
    /// the application's name: `hello_worker`, or `HelloWorker` for Mix.
    pub entry: Option<String>,
    /// Defaults to `__midgard_call__` for Elixir modules, `handle` otherwise.
    pub function: Option<String>,
    pub protocol: Option<Protocol>,
    /// Defaults to `<project>/<app>.midgard`.
    pub output: Option<PathBuf>,
}

/// A written artifact, read back through the runtime's own reader.
#[derive(Debug, Clone)]
pub struct Packed {
    pub path: PathBuf,
    pub kind: Kind,
    pub manifest: Manifest,
    /// What the shipped modules weighed before stripping.
    pub original_bytes: usize,
}

/// Packs a project and writes the artifact.
pub fn pack(options: &PackOptions) -> Result<Packed, PackError> {
    let project = Project::detect(&options.project)?;
    let toolchain = Toolchain::discover(&options.toolchain)?;
    let prepared = prepare(&project, &toolchain, options)?;
    let output =
        options.output.clone().unwrap_or_else(|| project.root.join(format!("{}.midgard", project.application)));
    publish(&output, &prepared.manifest, &prepared.closure)?;
    let written = artifact::read(&output)?;
    Ok(Packed {
        path: output,
        kind: project.kind,
        manifest: written.manifest,
        original_bytes: prepared.original_bytes(),
    })
}

/// A resolved pack, before anything is written: what `pack` writes and what
/// `dev` deploys straight into its runtime.
#[derive(Debug, Clone)]
pub struct Prepared {
    pub manifest: Value,
    pub closure: Closure,
}

impl Prepared {
    pub fn original_bytes(&self) -> usize {
        self.closure.modules.iter().map(|m| m.original_size).sum()
    }

    /// The deploy this pack describes, checked by the runtime's reader.
    pub fn plan(&self, settings: WorkerSettings) -> Result<DeployPlan, PackError> {
        let manifest = Manifest::from_value(self.manifest.clone())?;
        // Both are sorted by module name, so they line up.
        let modules = self.closure.modules.iter().map(|m| Arc::from(m.bytes.as_slice())).collect();
        Ok(DeployPlan { version: manifest.version(), manifest, modules, settings })
    }
}

/// Resolves what ships from a compiled project, and the manifest naming it.
pub fn prepare(project: &Project, toolchain: &Toolchain, options: &PackOptions) -> Result<Prepared, PackError> {
    let closure = closure::resolve(project, toolchain)?;
    let entry = entry_module(project, options.entry.as_deref())?;
    let function = options.function.clone().unwrap_or_else(|| {
        if entry.as_str().starts_with("Elixir.") { "__midgard_call__".into() } else { "handle".into() }
    });
    check_entrypoint(&closure, &entry, &function)?;
    let protocol = options.protocol.unwrap_or(Protocol::MidgardBytesV1);
    let manifest = manifest_json(project, toolchain, &closure, &entry, &function, protocol);
    Ok(Prepared { manifest, closure })
}

/// `--entry` as a BEAM module name: Elixir aliases gain their `Elixir.`
/// prefix, Erlang atoms stay as they are. Without `--entry`, the
/// application's name, camelized for Mix as `mix new` names the module.
fn entry_module(project: &Project, entry: Option<&str>) -> Result<ModuleName, PackError> {
    let name = match entry {
        Some(entry) if entry.starts_with("Elixir.") || entry.starts_with(|c: char| c.is_ascii_lowercase()) => {
            entry.to_owned()
        }
        Some(alias) => format!("Elixir.{alias}"),
        None if project.kind == Kind::Mix => format!("Elixir.{}", camelize(&project.application)),
        None => project.application.clone(),
    };
    name.parse().map_err(|error: crate::names::NameError| PackError::Entrypoint(error.to_string()))
}

fn camelize(name: &str) -> String {
    name.split('_')
        .map(|part| {
            let mut chars = part.chars();
            chars.next().map(|first| first.to_ascii_uppercase().to_string() + chars.as_str()).unwrap_or_default()
        })
        .collect()
}

/// The entry module must be the application's own and export `function/1`.
fn check_entrypoint(closure: &Closure, entry: &ModuleName, function: &str) -> Result<(), PackError> {
    let module = closure.modules.iter().find(|m| m.name == entry.as_str()).ok_or_else(|| {
        PackError::Entrypoint(format!("{entry} isn't one of {}'s modules; pass --entry", closure.application))
    })?;
    if module.owner != closure.application {
        return Err(PackError::Entrypoint(format!(
            "{entry} belongs to {}, not {}; the entry module must be the application's own",
            module.owner, closure.application
        )));
    }
    let beam = Beam::parse(module.bytes.clone()).map_err(|error| PackError::Entrypoint(format!("{entry}: {error}")))?;
    let atoms = beam.atoms().map_err(|error| PackError::Entrypoint(format!("{entry}: {error}")))?;
    let exports = beam.exports(&atoms).map_err(|error| PackError::Entrypoint(format!("{entry}: {error}")))?;
    if !exports.iter().any(|f| f.name == function && f.arity == 1) {
        return Err(PackError::Entrypoint(format!("{entry} doesn't export {function}/1; pass --function")));
    }
    Ok(())
}

/// The manifest Packer writes (RFD0002). serde_json's maps keep keys sorted,
/// so the bytes are the same as `Packer.JSON`'s canonical form.
fn manifest_json(
    project: &Project,
    toolchain: &Toolchain,
    closure: &Closure,
    entry: &ModuleName,
    function: &str,
    protocol: Protocol,
) -> Value {
    let (format_version, compiler) = match &project.gleam_version {
        Some(gleam) => (2, json!({"gleam_version": gleam, "otp_release": toolchain.otp_release})),
        // Format 1 names an Elixir version; an Erlang project packed
        // without Elixir has none to name.
        None => (
            1,
            json!({
                "elixir_version": toolchain.elixir_version.as_deref().unwrap_or("none"),
                "otp_release": toolchain.otp_release,
            }),
        ),
    };
    json!({
        "format": "midgard.beam",
        "format_version": format_version,
        "application": closure.application,
        "entrypoint": {"module": entry.as_str(), "function": function, "arity": 1, "protocol": protocol.as_str()},
        "compiler": compiler,
        "target": {"runtime": "libbeam", "contract": "provisional-isolate-v1", "execution": "not_verified"},
        "dependencies": closure.dependencies.iter().map(|d| json!({
            "app": d.app,
            "version": d.version,
            "modules": d.modules,
        })).collect::<Vec<_>>(),
        "modules": closure.modules.iter().map(|m| json!({
            "name": m.name,
            "owner": m.owner,
            "path": format!("modules/{}.beam", m.name),
            "size": m.bytes.len(),
            "sha256": Sha256::of(&m.bytes).to_string(),
        })).collect::<Vec<_>>(),
        "required_capabilities": [],
    })
}

/// Writes the artifact beside `output`, then swaps it into place. An
/// existing `output` is replaced only if it is an artifact.
fn publish(output: &Path, manifest: &Value, closure: &Closure) -> Result<(), PackError> {
    let io = |path: &Path| {
        let path = path.to_owned();
        move |source| PackError::Io { path, source }
    };
    if output.exists() && !is_artifact(output) {
        return Err(PackError::Project(format!(
            "{} exists and isn't an artifact; refusing to replace it",
            output.display()
        )));
    }
    let parent = output.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    let name = output.file_name().ok_or_else(|| PackError::Project("the output needs a file name".into()))?;
    let staged = parent.join(format!(".{}.{}.tmp", name.to_string_lossy(), std::process::id()));
    let _ = fs::remove_dir_all(&staged);
    fs::create_dir_all(staged.join("modules")).map_err(io(&staged))?;
    for module in &closure.modules {
        let path = staged.join("modules").join(format!("{}.beam", module.name));
        fs::write(&path, &module.bytes).map_err(io(&path))?;
    }
    let manifest_path = staged.join("manifest.json");
    fs::write(&manifest_path, serde_json::to_vec(manifest).expect("manifest JSON")).map_err(io(&manifest_path))?;

    if output.exists() {
        let retired = parent.join(format!(".{}.{}.old", name.to_string_lossy(), std::process::id()));
        let _ = fs::remove_dir_all(&retired);
        fs::rename(output, &retired).map_err(io(output))?;
        fs::rename(&staged, output).map_err(io(output))?;
        let _ = fs::remove_dir_all(&retired);
    } else {
        fs::rename(&staged, output).map_err(io(output))?;
    }
    Ok(())
}

/// A directory holding exactly `manifest.json` and `modules/`.
fn is_artifact(path: &Path) -> bool {
    let Ok(entries) = fs::read_dir(path) else { return false };
    let mut names: Vec<String> =
        entries.filter_map(|e| e.ok()).map(|e| e.file_name().to_string_lossy().into_owned()).collect();
    names.sort();
    names == ["manifest.json", "modules"]
}

/// Removes an artifact `pack` wrote, after its check failed.
pub fn discard(packed: &Packed) {
    if is_artifact(&packed.path) {
        let _ = fs::remove_dir_all(&packed.path);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn camelizes_like_mix_new() {
        assert_eq!(camelize("hello_worker"), "HelloWorker");
        assert_eq!(camelize("hola_mundo2"), "HolaMundo2");
        assert_eq!(camelize("x"), "X");
    }
}
