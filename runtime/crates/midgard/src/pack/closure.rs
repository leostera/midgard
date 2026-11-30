//! What ships (RFD0007): the project's applications whole, and from Elixir
//! and OTP only the modules the project can reach.
//!
//! Applications come from `.app` files, as in `mix release`. Modules are
//! reached through imports, external fun literals (`fun m:f/a`), and, for a
//! consolidated protocol, the implementations its atom table names: the
//! three rules of `Packer.RuntimeClosure`.

use std::cmp::Ordering;
use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::fs;
use std::path::{Path, PathBuf};

use super::app::{AppFile, Need};
use super::beam::Beam;
use super::etf::Term;
use super::project::{Project, Toolchain, sorted_entries};
use super::{PackError, closure_error};
use crate::manifest::MAX_MODULES;

/// Where an application was found.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Origin {
    /// The project's library directories: it ships whole.
    Project,
    /// Elixir or OTP: only what the closure reaches ships.
    Toolchain,
}

#[derive(Debug, Clone)]
pub struct App {
    pub file: AppFile,
    pub ebin: PathBuf,
    pub origin: Origin,
}

#[derive(Debug, Clone)]
struct Source {
    app: String,
    path: PathBuf,
}

/// A module that ships, already stripped.
#[derive(Debug, Clone)]
pub struct ShippedModule {
    pub name: String,
    pub owner: String,
    pub bytes: Vec<u8>,
    /// The compiler's bytes, before stripping.
    pub original_size: usize,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DependencyRecord {
    pub app: String,
    pub version: String,
    pub modules: Vec<String>,
}

/// Everything an artifact holds, sorted by module name.
#[derive(Debug, Clone)]
pub struct Closure {
    pub application: String,
    pub modules: Vec<ShippedModule>,
    pub dependencies: Vec<DependencyRecord>,
}

pub fn resolve(project: &Project, toolchain: &Toolchain) -> Result<Closure, PackError> {
    let mut roots: Vec<(PathBuf, Origin)> = project.lib_dirs.iter().map(|dir| (dir.clone(), Origin::Project)).collect();
    if let Some(elixir) = &toolchain.elixir_lib {
        roots.push((elixir.clone(), Origin::Toolchain));
    }
    roots.push((toolchain.otp_lib.clone(), Origin::Toolchain));
    let apps = index_apps(&roots)?;

    if !apps.get(&project.application).is_some_and(|app| app.origin == Origin::Project) {
        return Err(closure_error(format!(
            "application {} isn't in the project's compiled output",
            project.application
        )));
    }
    let shipped_apps = project_applications(&apps, &project.application)?;
    let modules = index_modules(&apps, project.consolidated.as_deref(), &project.application)?;

    let mut seeds = Vec::new();
    for name in &shipped_apps {
        for module in &apps[name].file.modules {
            seeds.push(module.clone());
        }
    }
    let found = walk(seeds, &modules)?;

    let mut owners: BTreeMap<&str, Vec<String>> = BTreeMap::new();
    for module in found.values() {
        if module.owner != project.application {
            owners.entry(&module.owner).or_default().push(module.name.clone());
        }
    }
    let dependencies = owners
        .into_iter()
        .map(|(app, mut names)| {
            names.sort();
            DependencyRecord { app: app.to_owned(), version: apps[app].file.vsn.clone(), modules: names }
        })
        .collect();
    Ok(Closure { application: project.application.clone(), modules: found.into_values().collect(), dependencies })
}

/// Every `<dir>/<entry>/ebin/<app>.app` under `roots`, the first found
/// winning: the project's directories, then Elixir's, then OTP's.
fn index_apps(roots: &[(PathBuf, Origin)]) -> Result<BTreeMap<String, App>, PackError> {
    let mut apps: BTreeMap<String, App> = BTreeMap::new();
    for (root, origin) in roots {
        if !root.is_dir() {
            continue;
        }
        let mut here: BTreeMap<String, App> = BTreeMap::new();
        for entry in sorted_entries(root)? {
            let ebin = entry.join("ebin");
            if !ebin.is_dir() {
                continue;
            }
            let app_files: Vec<PathBuf> = sorted_entries(&ebin)?
                .into_iter()
                .filter(|path| path.extension().is_some_and(|e| e == "app"))
                .collect();
            let [app_file] = app_files.as_slice() else { continue };
            let text = super::project::read_text(app_file)?;
            let file =
                AppFile::parse(&text).map_err(|error| closure_error(format!("{}: {error}", app_file.display())))?;
            let app = App { file, ebin, origin: *origin };
            // Two versions of one application in one directory: the newer wins.
            match here.get(&app.file.name) {
                Some(existing) if compare_versions(&existing.file.vsn, &app.file.vsn) != Ordering::Less => {}
                _ => {
                    here.insert(app.file.name.clone(), app);
                }
            }
        }
        for (name, app) in here {
            apps.entry(name).or_insert(app);
        }
    }
    Ok(apps)
}

/// The project applications `root` needs, itself included: these ship whole.
/// Toolchain applications it needs contribute what the closure reaches.
fn project_applications(apps: &BTreeMap<String, App>, root: &str) -> Result<Vec<String>, PackError> {
    let mut seen = BTreeSet::from([root.to_owned()]);
    let mut pending = vec![root.to_owned()];
    let mut ordered = Vec::new();
    while let Some(name) = pending.pop() {
        ordered.push(name.clone());
        for (dependency, need) in apps[&name].file.dependencies() {
            match apps.get(dependency) {
                Some(app) if app.origin == Origin::Project => {
                    if seen.insert(dependency.to_owned()) {
                        pending.push(dependency.to_owned());
                    }
                }
                Some(_) => {}
                None if need == Need::Optional => {}
                None => {
                    return Err(closure_error(format!(
                        "{name} needs application {dependency}, which isn't in the project's output, Elixir or OTP"
                    )));
                }
            }
        }
    }
    ordered.sort();
    Ok(ordered)
}

/// Module name to file. A project application's modules are what its `.app`
/// lists, nothing else in its `ebin`; a toolchain application offers every
/// BEAM in its `ebin`. Consolidated protocols replace every other copy and
/// belong to the project's application.
fn index_modules(
    apps: &BTreeMap<String, App>,
    consolidated: Option<&Path>,
    application: &str,
) -> Result<BTreeMap<String, Source>, PackError> {
    let mut modules: BTreeMap<String, Source> = BTreeMap::new();
    for (name, app) in apps.iter().filter(|(_, app)| app.origin == Origin::Project) {
        for module in &app.file.modules {
            let path = app.ebin.join(format!("{module}.beam"));
            if !path.is_file() {
                return Err(closure_error(format!("{name}.app lists {module}, but {} doesn't exist", path.display())));
            }
            if let Some(other) = modules.get(module) {
                return Err(closure_error(format!("module {module} is in both {} and {name}", other.app)));
            }
            modules.insert(module.clone(), Source { app: name.clone(), path });
        }
    }
    for (name, app) in apps.iter().filter(|(_, app)| app.origin == Origin::Toolchain) {
        for path in beams_in(&app.ebin)? {
            let module = path.file_stem().unwrap().to_string_lossy().into_owned();
            modules.entry(module).or_insert(Source { app: name.clone(), path });
        }
    }
    if let Some(dir) = consolidated {
        for path in beams_in(dir)? {
            let module = path.file_stem().unwrap().to_string_lossy().into_owned();
            modules.insert(module, Source { app: application.to_owned(), path });
        }
    }
    Ok(modules)
}

fn beams_in(dir: &Path) -> Result<Vec<PathBuf>, PackError> {
    Ok(sorted_entries(dir)?.into_iter().filter(|path| path.extension().is_some_and(|e| e == "beam")).collect())
}

/// Follows the closure from `seeds`. `erlang` is native in libbeam.
fn walk(seeds: Vec<String>, index: &BTreeMap<String, Source>) -> Result<BTreeMap<String, ShippedModule>, PackError> {
    let mut found: BTreeMap<String, ShippedModule> = BTreeMap::new();
    let mut queued: BTreeSet<String> = BTreeSet::new();
    let mut queue: VecDeque<(String, Option<String>)> = VecDeque::new();
    for seed in seeds {
        if queued.insert(seed.clone()) {
            queue.push_back((seed, None));
        }
    }
    while let Some((module, needed_by)) = queue.pop_front() {
        if module == "erlang" {
            continue;
        }
        if found.len() == MAX_MODULES {
            return Err(closure_error(format!(
                "the closure exceeds {MAX_MODULES} modules, the most an artifact holds"
            )));
        }
        let source = index.get(&module).ok_or_else(|| match &needed_by {
            Some(importer) => closure_error(format!("{importer} needs module {module}, which no application provides")),
            None => closure_error(format!("module {module} has no BEAM file")),
        })?;
        let bytes = fs::read(&source.path)
            .map_err(|source_error| PackError::Io { path: source.path.clone(), source: source_error })?;
        let original_size = bytes.len();
        let beam = Beam::parse(bytes)
            .map_err(|error| PackError::Beam { path: source.path.clone(), message: error.to_string() })?;
        let edges =
            edges(&beam, &module, index).map_err(|message| PackError::Beam { path: source.path.clone(), message })?;
        for edge in edges {
            if queued.insert(edge.clone()) {
                queue.push_back((edge, Some(module.clone())));
            }
        }
        found.insert(
            module.clone(),
            ShippedModule { name: module, owner: source.app.clone(), bytes: beam.strip(), original_size },
        );
    }
    Ok(found)
}

/// The modules `beam` can reach: its imports, its external fun literals and,
/// for a consolidated protocol, the implementations its atoms name.
fn edges(beam: &Beam, module: &str, index: &BTreeMap<String, Source>) -> Result<BTreeSet<String>, String> {
    let atoms = beam.atoms().map_err(|error| error.to_string())?;
    if atoms[0] != module {
        return Err(format!("the file is named {module}.beam but defines module {}", atoms[0]));
    }
    let mut edges: BTreeSet<String> = BTreeSet::new();
    for import in beam.imports(&atoms).map_err(|error| error.to_string())? {
        edges.insert(import.module);
    }
    for literal in beam.literals().map_err(|error| error.to_string())? {
        literal.visit(&mut |term| {
            if let Term::Export { module, .. } = term {
                edges.insert(module.clone());
            }
        });
    }
    let exports = beam.exports(&atoms).map_err(|error| error.to_string())?;
    if exports.iter().any(|f| f.name == "__protocol__" && f.arity == 1) {
        // A consolidated protocol names its implementations only as atoms in
        // impl_for/1. Atoms that merely share the prefix and name no module,
        // such as Inspect.Opts' fields, are skipped.
        let prefix = format!("{module}.");
        edges.extend(atoms.iter().filter(|atom| atom.starts_with(&prefix) && index.contains_key(*atom)).cloned());
    }
    edges.remove(module);
    Ok(edges)
}

/// Orders `8.1.1` before `8.10`: numeric runs compare as numbers.
fn compare_versions(a: &str, b: &str) -> Ordering {
    let parts = |s: &str| -> Vec<Result<u64, String>> {
        s.split(['.', '-', '+']).map(|part| part.parse::<u64>().map_err(|_| part.to_owned())).collect()
    };
    parts(a).cmp(&parts(b))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compares_versions_numerically() {
        assert_eq!(compare_versions("8.1.1", "8.10"), Ordering::Less);
        assert_eq!(compare_versions("8.2", "8.1.1"), Ordering::Greater);
        assert_eq!(compare_versions("1.0", "1.0"), Ordering::Equal);
    }
}
