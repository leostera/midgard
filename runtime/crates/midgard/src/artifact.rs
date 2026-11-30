//! Reads a packed `.midgard/` directory: exactly `manifest.json` and
//! `modules/`, no symlinks, every module the size and hash the manifest says.

use std::collections::BTreeSet;
use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use crate::manifest::{MAX_MANIFEST_BYTES, MAX_MODULE_BYTES, Manifest, ManifestError};
use crate::names::Sha256;

#[derive(Debug, thiserror::Error)]
pub enum ArtifactError {
    #[error("{path}: {message}")]
    Layout { path: PathBuf, message: String },
    #[error("{path}: {source}")]
    Io { path: PathBuf, source: std::io::Error },
    #[error("{path}/manifest.json: {source}")]
    Manifest { path: PathBuf, source: ManifestError },
}

/// A manifest and its modules' bytes, in manifest order.
#[derive(Debug, Clone)]
pub struct Artifact {
    pub manifest: Manifest,
    pub modules: Vec<Arc<[u8]>>,
}

fn layout(path: &Path, message: impl Into<String>) -> ArtifactError {
    ArtifactError::Layout { path: path.to_owned(), message: message.into() }
}

fn io(path: &Path) -> impl FnOnce(std::io::Error) -> ArtifactError + '_ {
    move |source| ArtifactError::Io { path: path.to_owned(), source }
}

fn real_directory(path: &Path) -> Result<(), ArtifactError> {
    let metadata = fs::symlink_metadata(path).map_err(io(path))?;
    if metadata.is_dir() { Ok(()) } else { Err(layout(path, "expected a directory, not a file or symlink")) }
}

fn exact_entries(path: &Path, expected: &BTreeSet<String>) -> Result<(), ArtifactError> {
    let mut found = BTreeSet::new();
    for entry in fs::read_dir(path).map_err(io(path))? {
        let name = entry.map_err(io(path))?.file_name();
        found.insert(name.to_string_lossy().into_owned());
    }
    if let Some(extra) = found.difference(expected).next() {
        return Err(layout(path, format!("undeclared file {extra:?}")));
    }
    if let Some(missing) = expected.difference(&found).next() {
        return Err(layout(path, format!("missing {missing:?}")));
    }
    Ok(())
}

/// Reads a regular file of 1 to `maximum` bytes, refusing symlinks.
fn bounded_file(path: &Path, maximum: usize) -> Result<Vec<u8>, ArtifactError> {
    let metadata = fs::symlink_metadata(path).map_err(io(path))?;
    if !metadata.is_file() {
        return Err(layout(path, "expected a regular file, not a directory or symlink"));
    }
    let size = usize::try_from(metadata.len()).unwrap_or(usize::MAX);
    if !(1..=maximum).contains(&size) {
        return Err(layout(path, format!("must be 1 to {maximum} bytes")));
    }
    let mut bytes = Vec::with_capacity(size);
    fs::File::open(path).map_err(io(path))?.take(maximum as u64 + 1).read_to_end(&mut bytes).map_err(io(path))?;
    if bytes.len() != size {
        return Err(layout(path, "changed while it was read"));
    }
    Ok(bytes)
}

pub fn read(path: &Path) -> Result<Artifact, ArtifactError> {
    real_directory(path)?;
    exact_entries(path, &["manifest.json".to_owned(), "modules".to_owned()].into())?;
    let manifest_bytes = bounded_file(&path.join("manifest.json"), MAX_MANIFEST_BYTES)?;
    let manifest =
        Manifest::parse(&manifest_bytes).map_err(|source| ArtifactError::Manifest { path: path.to_owned(), source })?;

    let directory = path.join("modules");
    real_directory(&directory)?;
    exact_entries(&directory, &manifest.modules.iter().map(|m| format!("{}.beam", m.name)).collect())?;
    let mut modules = Vec::with_capacity(manifest.modules.len());
    for record in &manifest.modules {
        let file = directory.join(format!("{}.beam", record.name));
        let bytes = bounded_file(&file, MAX_MODULE_BYTES)?;
        if bytes.len() != record.size || Sha256::of(&bytes) != record.sha256 {
            return Err(layout(&file, "size or SHA-256 differs from the manifest"));
        }
        modules.push(Arc::from(bytes));
    }
    Ok(Artifact { manifest, modules })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::manifest::tests::manifest_json;

    fn write_artifact(root: &Path, modules: &[(&str, &[u8])]) -> PathBuf {
        let path = root.join("demo.midgard");
        fs::create_dir_all(path.join("modules")).unwrap();
        fs::write(path.join("manifest.json"), manifest_json(modules).to_string()).unwrap();
        for (name, bytes) in modules {
            fs::write(path.join("modules").join(format!("{name}.beam")), bytes).unwrap();
        }
        path
    }

    /// A directory for one test, removed when it drops.
    fn scratch(test: &str) -> tempfile::TempDir {
        tempfile::Builder::new().prefix(&format!("midgard-artifact-{test}-")).tempdir().unwrap()
    }

    #[test]
    fn reads_modules_in_manifest_order() {
        let root = scratch("reads");
        let path = write_artifact(root.path(), &[("demo", b"one"), ("demo_lib", b"two")]);
        let artifact = read(&path).unwrap();
        assert_eq!(artifact.modules.iter().map(|m| &m[..]).collect::<Vec<_>>(), [&b"one"[..], &b"two"[..]]);
    }

    #[test]
    fn rejects_tampering_and_strays() {
        let root = scratch("tamper");
        let path = write_artifact(root.path(), &[("demo", b"one")]);
        fs::write(path.join("modules/demo.beam"), b"ONE").unwrap();
        assert!(read(&path).unwrap_err().to_string().contains("SHA-256"));

        let root = scratch("stray");
        let path = write_artifact(root.path(), &[("demo", b"one")]);
        fs::write(path.join("modules/extra.beam"), b"x").unwrap();
        assert!(read(&path).unwrap_err().to_string().contains("undeclared"));

        let root = scratch("missing");
        let path = write_artifact(root.path(), &[("demo", b"one")]);
        fs::remove_file(path.join("modules/demo.beam")).unwrap();
        assert!(read(&path).unwrap_err().to_string().contains("missing"));
    }

    #[cfg(unix)]
    #[test]
    fn rejects_symlinked_modules() {
        let root = scratch("symlink");
        let path = write_artifact(root.path(), &[("demo", b"one")]);
        fs::write(root.path().join("elsewhere"), b"one").unwrap();
        fs::remove_file(path.join("modules/demo.beam")).unwrap();
        std::os::unix::fs::symlink(root.path().join("elsewhere"), path.join("modules/demo.beam")).unwrap();
        assert!(read(&path).unwrap_err().to_string().contains("symlink"));
    }
}
