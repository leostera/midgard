//! `midgard dev` (RFD0007): builds, packs and serves a project, and does it
//! again whenever its sources change.
//!
//! The loop runs the project's own build tool, packs in memory with the same
//! code as `midgard pack`, and deploys into a runtime in this process through
//! the same path the control API uses. A failed build, pack or deploy is
//! reported and the version already serving keeps serving.

use std::collections::{BTreeMap, BTreeSet};
use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, Instant};

use notify::event::{AccessKind, AccessMode, EventKind};
use notify::{RecursiveMode, Watcher};
use tokio::sync::mpsc;

use crate::config::{SocketConfig, WorkerSettings};
use crate::engine::DeployResult;
use crate::manifest::VersionId;
use crate::names::{Sha256, WorkerName};
use crate::pack::project::{Kind, Project, Toolchain};
use crate::pack::{self, PackError, PackOptions};
use crate::serve::{Runtime, ServeError, ServeOptions};

/// How long sources must go without a change before a rebuild starts, so an
/// editor saving several files, or a branch switch, builds once.
const SETTLE: Duration = Duration::from_millis(150);

/// Directories that hold build output or dependencies. Changes there never
/// start a build; most are written by the build itself. Hidden directories
/// (`.git`, `.elixir_ls`, `.rebar3`) are skipped as well, as is every hidden
/// file: no build reads them, and editors and tools write their scratch
/// files that way (Vim's `.x.swp`, Emacs's `.#x`, `sed -i`'s `.!123!x`).
const IGNORED: [&str; 5] = ["_build", "deps", "build", "target", "node_modules"];

#[derive(Debug, Clone)]
pub struct DevOptions {
    pub pack: PackOptions,
    /// Where to serve, as `host:port`.
    pub listen: String,
    pub settings: WorkerSettings,
    pub engine_threads: u32,
    pub module_cache_bytes: usize,
}

/// What the loop did, for the CLI to print and tests to wait on.
#[derive(Debug, Clone)]
pub enum DevEvent {
    Serving {
        address: SocketAddr,
        worker: WorkerName,
    },
    Watching {
        paths: Vec<PathBuf>,
    },
    Changed {
        paths: Vec<PathBuf>,
    },
    Built {
        command: String,
        elapsed: Duration,
    },
    /// The build failed; `serving` is what still serves.
    BuildFailed {
        command: String,
        output: String,
        serving: Option<VersionId>,
    },
    Packed {
        modules: usize,
        bytes: usize,
        changed: usize,
        elapsed: Duration,
    },
    Deployed {
        version: VersionId,
        previous: Option<VersionId>,
        load_ms: f64,
    },
    Unchanged {
        version: VersionId,
    },
    /// Packing or deploying failed; `serving` is what still serves.
    Failed {
        stage: &'static str,
        message: String,
        serving: Option<VersionId>,
    },
}

#[derive(Debug, thiserror::Error)]
pub enum DevError {
    #[error(transparent)]
    Pack(#[from] PackError),
    #[error(transparent)]
    Serve(#[from] ServeError),
    #[error("can't watch {path}: {source}")]
    Watch { path: PathBuf, source: notify::Error },
}

/// Runs until `stop` completes, then shuts the runtime down.
pub async fn run(
    options: DevOptions,
    events: mpsc::UnboundedSender<DevEvent>,
    stop: impl Future<Output = ()>,
) -> Result<(), DevError> {
    let located = Project::locate(&options.pack.project)?;
    let toolchain_options = options.pack.toolchain.clone();
    let toolchain = tokio::task::spawn_blocking(move || Toolchain::discover(&toolchain_options))
        .await
        .expect("toolchain discovery panicked")?;
    let worker: WorkerName = located.application.parse().unwrap_or_else(|_| "dev".parse().unwrap());

    let runtime = Runtime::start(ServeOptions {
        config: None,
        listen: vec![SocketConfig { address: options.listen.clone(), worker: worker.clone() }],
        control: None,
        control_token: None,
        engine_threads: options.engine_threads,
        module_cache_bytes: options.module_cache_bytes,
    })
    .await?;
    for socket in &runtime.sockets {
        let _ = events.send(DevEvent::Serving { address: socket.address, worker: worker.clone() });
    }

    let (notifications, mut notified) = mpsc::unbounded_channel::<PathBuf>();
    // Watchers report real paths (FSEvents resolves /var to /private/var),
    // so compare against the real paths of what we watch.
    let watched: Vec<PathBuf> =
        watched_paths(&located).into_iter().map(|path| std::fs::canonicalize(&path).unwrap_or(path)).collect();
    let root = std::fs::canonicalize(&located.root).unwrap_or(located.root.clone());
    let mut sources = Sources::new(located.kind, root);
    sources.record(&watched);
    let mut watcher = notify::recommended_watcher(move |event: notify::Result<notify::Event>| {
        if let Ok(event) = event
            && may_change_content(&event.kind)
        {
            for path in event.paths {
                let _ = notifications.send(path);
            }
        }
    })
    .map_err(|source| DevError::Watch { path: located.root.clone(), source })?;
    for path in &watched {
        watcher
            .watch(path, RecursiveMode::Recursive)
            .map_err(|source| DevError::Watch { path: path.clone(), source })?;
    }
    let _ = events.send(DevEvent::Watching { paths: watched });

    let mut session = Session {
        options,
        kind: located.kind,
        lib_dirs: located.lib_dirs.clone(),
        toolchain,
        worker,
        runtime: &runtime,
        events: &events,
        serving: None,
        hashes: BTreeMap::new(),
    };
    tokio::pin!(stop);
    let mut pending: Vec<PathBuf> = Vec::new();
    session.cycle(&[]).await;
    loop {
        tokio::select! {
            () = &mut stop => break,
            path = notified.recv() => {
                let Some(path) = path else { break };
                if sources.changed(&path) {
                    pending.push(path);
                }
                if pending.is_empty() {
                    continue;
                }
                // Let the burst settle, then build once for all of it. Only a
                // change keeps it unsettled, so no stream of other events can
                // hold the build back.
                let mut settled = tokio::time::Instant::now() + SETTLE;
                while let Ok(Some(path)) = tokio::time::timeout_at(settled, notified.recv()).await {
                    if sources.changed(&path) {
                        pending.push(path);
                        settled = tokio::time::Instant::now() + SETTLE;
                    }
                }
                pending.sort();
                pending.dedup();
                let changed = std::mem::take(&mut pending);
                let _ = events.send(DevEvent::Changed { paths: changed.iter().map(|path| sources.relative(path)).collect() });
                session.cycle(&changed).await;
            }
        }
    }
    drop(watcher);
    runtime.shutdown().await;
    Ok(())
}

struct Session<'a> {
    options: DevOptions,
    kind: Kind,
    /// Where the build writes BEAM files.
    lib_dirs: Vec<PathBuf>,
    toolchain: Toolchain,
    worker: WorkerName,
    runtime: &'a Runtime,
    events: &'a mpsc::UnboundedSender<DevEvent>,
    serving: Option<VersionId>,
    /// The modules last deployed, to say how many changed.
    hashes: BTreeMap<String, Sha256>,
}

impl Session<'_> {
    /// Build, pack, deploy, after the sources at `changed` changed. Each step
    /// reports what happened; a failure ends the cycle and leaves the serving
    /// version alone.
    async fn cycle(&mut self, changed: &[PathBuf]) {
        let project_options = &self.options.pack.project;
        let (kind, root, env) = (self.kind, project_options.root.clone(), project_options.env.clone());
        let stale = (kind == Kind::Rebar3).then(|| (self.lib_dirs.clone(), changed.to_vec()));
        let outcome = tokio::task::spawn_blocking(move || {
            if let Some((lib_dirs, changed)) = stale {
                forget_stale_beams(&lib_dirs, &changed);
            }
            build(kind, &root, env.as_deref())
        })
        .await
        .expect("build panicked");
        match outcome {
            Ok(Some(Built { command, elapsed })) => {
                let _ = self.events.send(DevEvent::Built { command, elapsed });
            }
            Ok(None) => {}
            Err(BuildFailed { command, output }) => {
                let _ = self.events.send(DevEvent::BuildFailed { command, output, serving: self.serving });
                return;
            }
        }

        let started = Instant::now();
        let options = self.options.pack.clone();
        let toolchain = self.toolchain.clone();
        let prepared = tokio::task::spawn_blocking(move || {
            let project = Project::detect(&options.project)?;
            pack::prepare(&project, &toolchain, &options)
        })
        .await
        .expect("packing panicked");
        let plan = match prepared.and_then(|prepared| prepared.plan(self.options.settings)) {
            Ok(plan) => plan,
            Err(error) => return self.failed("pack", error.to_string()),
        };
        let hashes: BTreeMap<String, Sha256> =
            plan.manifest.modules.iter().map(|m| (m.name.as_str().to_owned(), m.sha256)).collect();
        let changed = hashes.iter().filter(|(name, hash)| self.hashes.get(*name) != Some(hash)).count();
        let _ = self.events.send(DevEvent::Packed {
            modules: hashes.len(),
            bytes: plan.manifest.total_bytes(),
            changed,
            elapsed: started.elapsed(),
        });

        match self.runtime.engine.deploy(self.worker.clone(), plan).await {
            Ok(report) => {
                self.hashes = hashes;
                self.serving = Some(report.version);
                let _ = self.events.send(match report.result {
                    DeployResult::Unchanged => DevEvent::Unchanged { version: report.version },
                    DeployResult::Created | DeployResult::Replaced => DevEvent::Deployed {
                        version: report.version,
                        previous: report.previous,
                        load_ms: report.load_ms,
                    },
                });
            }
            Err(error) => self.failed("deploy", error.to_string()),
        }
    }

    fn failed(&self, stage: &'static str, message: String) {
        let _ = self.events.send(DevEvent::Failed { stage, message, serving: self.serving });
    }
}

/// Whether a watcher event can mean a file holds something new. Linux reports
/// every open and read, including the loop's own when it hashes what changed;
/// letting those through would have each look at the files cause another.
fn may_change_content(kind: &EventKind) -> bool {
    match kind {
        EventKind::Access(AccessKind::Close(AccessMode::Write)) => true,
        EventKind::Access(_) => false,
        _ => true,
    }
}

/// A build that ran.
#[derive(Debug, Clone)]
pub struct Built {
    pub command: String,
    pub elapsed: Duration,
}

#[derive(Debug, thiserror::Error)]
#[error("{command} failed:\n{}", output.trim_end())]
pub struct BuildFailed {
    pub command: String,
    pub output: String,
}

/// Builds a project as `dev` does before each pack. Returns `None` for
/// `--lib` projects, which someone else builds.
pub fn build(kind: Kind, root: &Path, env: Option<&str>) -> Result<Option<Built>, BuildFailed> {
    let Some(command) = build_command(kind, env) else { return Ok(None) };
    let started = Instant::now();
    let label = command.join(" ");
    // Mix builds into _build/$MIX_ENV, which is where the pack reads.
    let mix_env = env.filter(|_| kind == Kind::Mix);
    match run_build(root, &command, mix_env) {
        Ok(()) => Ok(Some(Built { command: label, elapsed: started.elapsed() })),
        Err(output) => Err(BuildFailed { command: label, output }),
    }
}

/// What to run before each pack. `--lib` projects are built by someone else.
fn build_command(kind: Kind, env: Option<&str>) -> Option<Vec<String>> {
    let words = |words: &[&str]| words.iter().map(|w| (*w).to_owned()).collect();
    match (kind, env) {
        (Kind::Mix, _) => Some(words(&["mix", "compile"])),
        (Kind::Rebar3, Some(profile)) if profile != "default" => Some(words(&["rebar3", "as", profile, "compile"])),
        (Kind::Rebar3, _) => Some(words(&["rebar3", "compile"])),
        (Kind::Gleam, _) => Some(words(&["gleam", "export", "erlang-shipment"])),
        (Kind::Libraries, _) => None,
    }
}

/// Runs the build, returning its output when it fails.
fn run_build(root: &Path, command: &[String], mix_env: Option<&str>) -> Result<(), String> {
    let mut build = Command::new(program(&command[0]));
    build.args(&command[1..]).current_dir(root);
    if let Some(env) = mix_env {
        build.env("MIX_ENV", env);
    }
    let output = build.output().map_err(|error| format!("can't run {}: {error}", command[0]))?;
    if output.status.success() {
        return Ok(());
    }
    let mut text = String::from_utf8_lossy(&output.stdout).into_owned();
    text.push_str(&String::from_utf8_lossy(&output.stderr));
    Err(text)
}

/// What to run for a build tool. On Windows `mix` is `mix.bat` and `rebar3`
/// is `rebar3.cmd`, which `Command` doesn't look for itself.
fn program(name: &str) -> PathBuf {
    let found = if cfg!(windows) {
        std::env::var_os("PATH").and_then(|path| on_path(name, &path, &["exe", "bat", "cmd"]))
    } else {
        None
    };
    found.unwrap_or_else(|| PathBuf::from(name))
}

/// The first `name.extension` on `path`, trying every extension in one
/// directory before the next, as Windows does.
fn on_path(name: &str, path: &std::ffi::OsStr, extensions: &[&str]) -> Option<PathBuf> {
    std::env::split_paths(path)
        .flat_map(|dir| extensions.iter().map(move |extension| dir.join(format!("{name}.{extension}"))))
        .find(|candidate| candidate.is_file())
}

/// The project directory, or for `--lib` projects the build output itself.
fn watched_paths(project: &Project) -> Vec<PathBuf> {
    match project.kind {
        Kind::Libraries => project.lib_dirs.clone(),
        _ => vec![project.root.clone()],
    }
}

/// rebar3 compiles a module again when its source is newer than its BEAM
/// file, comparing times to the second. A source changed in the second its
/// BEAM was written, or while a build that had read it was running, looks
/// compiled; without its BEAM file rebar3 compiles it again.
fn forget_stale_beams(lib_dirs: &[PathBuf], changed: &[PathBuf]) {
    for source in changed.iter().filter(|path| path.extension().is_some_and(|e| e == "erl")) {
        let (Some(module), Some(edited)) = (source.file_stem(), modified_second(source)) else { continue };
        let mut beam = module.to_os_string();
        beam.push(".beam");
        for lib_dir in lib_dirs {
            let Ok(apps) = std::fs::read_dir(lib_dir) else { continue };
            for app in apps.flatten() {
                let compiled = app.path().join("ebin").join(&beam);
                if modified_second(&compiled).is_some_and(|written| written >= edited) {
                    let _ = std::fs::remove_file(&compiled);
                }
            }
        }
    }
}

fn modified_second(path: &Path) -> Option<u64> {
    let modified = std::fs::metadata(path).ok()?.modified().ok()?;
    Some(modified.duration_since(std::time::UNIX_EPOCH).ok()?.as_secs())
}

/// The files a build reads: which paths count, and what each held when last
/// looked at. Build tools rewrite files they read (rebar3 writes rebar.lock
/// on every compile) and editors save unchanged buffers, so only a change of
/// content counts, or the loop would rebuild forever.
struct Sources {
    kind: Kind,
    /// The project directory's real path.
    root: PathBuf,
    files: BTreeMap<PathBuf, Sha256>,
}

impl Sources {
    fn new(kind: Kind, root: PathBuf) -> Sources {
        Sources { kind, root, files: BTreeMap::new() }
    }

    /// Remembers what every relevant file under `paths` holds.
    fn record(&mut self, paths: &[PathBuf]) {
        for path in paths {
            self.scan(path);
        }
    }

    /// The path as the developer knows it: relative to the project.
    fn relative(&self, path: &Path) -> PathBuf {
        path.strip_prefix(&self.root).unwrap_or(path).to_path_buf()
    }

    /// Whether `path` holds something other than when last looked at, and
    /// remembers what it holds now. A directory is looked at whole: one moved
    /// into place brings files that report no changes of their own.
    fn changed(&mut self, path: &Path) -> bool {
        match std::fs::symlink_metadata(path) {
            Ok(metadata) if metadata.is_dir() => self.descends(path) && self.scan(path),
            Ok(metadata) if metadata.is_file() => relevant(path, self.kind, &self.root) && self.file_changed(path),
            // Gone, or a link: forget it and whatever was under it.
            _ => self.forget(path),
        }
    }

    /// `changed` for every relevant file under `directory`, and for the
    /// files remembered there that are gone.
    fn scan(&mut self, directory: &Path) -> bool {
        let mut changed = false;
        let mut present = BTreeSet::new();
        let mut directories = vec![directory.to_path_buf()];
        while let Some(next) = directories.pop() {
            let Ok(entries) = std::fs::read_dir(&next) else { continue };
            for entry in entries.flatten() {
                let (path, Ok(kind)) = (entry.path(), entry.file_type()) else { continue };
                if kind.is_dir() && self.descends(&path) {
                    directories.push(path);
                } else if kind.is_file() && relevant(&path, self.kind, &self.root) {
                    changed |= self.file_changed(&path);
                    present.insert(path);
                }
            }
        }
        let gone: Vec<PathBuf> = self.under(directory).filter(|path| !present.contains(*path)).cloned().collect();
        for path in &gone {
            self.files.remove(path);
        }
        changed || !gone.is_empty()
    }

    fn file_changed(&mut self, path: &Path) -> bool {
        let Ok(bytes) = std::fs::read(path) else { return self.forget(path) };
        let digest = Sha256::of(&bytes);
        self.files.insert(path.to_path_buf(), digest) != Some(digest)
    }

    fn forget(&mut self, path: &Path) -> bool {
        let gone: Vec<PathBuf> = self.under(path).cloned().collect();
        for path in &gone {
            self.files.remove(path);
        }
        !gone.is_empty()
    }

    /// The files remembered at or under `path`. Paths order component by
    /// component, so they are the ones from `path` on that start with it.
    fn under<'a>(&'a self, path: &'a Path) -> impl Iterator<Item = &'a PathBuf> + 'a {
        self.files.range(path.to_path_buf()..).map(|(path, _)| path).take_while(move |next| next.starts_with(path))
    }

    /// Whether files under `directory` can start a build.
    fn descends(&self, directory: &Path) -> bool {
        match self.kind {
            Kind::Libraries => true,
            _ => directory.strip_prefix(&self.root).is_ok_and(|relative| !skipped(relative)),
        }
    }
}

/// Whether a change to the file at `path` should start a build.
fn relevant(path: &Path, kind: Kind, root: &Path) -> bool {
    if kind == Kind::Libraries {
        return path.extension().is_some_and(|e| e == "beam" || e == "app");
    }
    let Ok(relative) = path.strip_prefix(root) else { return false };
    let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    // Backups, and the file Vim writes to test whether it can write here.
    let scratch = name.ends_with('~') || name == "4913";
    !skipped(relative) && !scratch
}

/// Build output, dependencies, and anything hidden.
fn skipped(relative: &Path) -> bool {
    relative.components().any(|part| {
        let part = part.as_os_str().to_string_lossy();
        part.starts_with('.') || IGNORED.contains(&part.as_ref()) || part.ends_with(".midgard")
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ignores_events_that_only_read() {
        use notify::event::{CreateKind, ModifyKind, RemoveKind, RenameMode};
        assert!(!may_change_content(&EventKind::Access(AccessKind::Open(AccessMode::Any))));
        assert!(!may_change_content(&EventKind::Access(AccessKind::Read)));
        assert!(!may_change_content(&EventKind::Access(AccessKind::Close(AccessMode::Read))));
        assert!(may_change_content(&EventKind::Access(AccessKind::Close(AccessMode::Write))));
        assert!(may_change_content(&EventKind::Create(CreateKind::File)));
        assert!(may_change_content(&EventKind::Modify(ModifyKind::Name(RenameMode::To))));
        assert!(may_change_content(&EventKind::Remove(RemoveKind::Any)));
        assert!(may_change_content(&EventKind::Any));
    }

    #[test]
    fn builds_on_source_changes_only() {
        // A project that itself lives under a directory named build.
        let root = Path::new("/home/me/build/app");
        let mix = |path: &str| relevant(Path::new(path), Kind::Mix, root);
        assert!(mix("/home/me/build/app/lib/app.ex"));
        assert!(mix("/home/me/build/app/mix.exs"));
        assert!(!mix("/home/me/build/app/_build/dev/lib/app/ebin/app.beam"));
        assert!(!mix("/home/me/build/app/deps/jason/lib/jason.ex"));
        assert!(!mix("/home/me/build/app/app.midgard/manifest.json"));
        assert!(!mix("/home/me/build/app/lib/.#app.ex"));
        assert!(!mix("/home/me/build/app/lib/.app.ex.swp"));
        assert!(!mix("/home/me/build/app/lib/.!4721!app.ex"));
        assert!(!mix("/home/me/build/app/lib/app.ex~"));
        assert!(!mix("/home/me/build/app/.elixir_ls/build/test/lib/app/ebin/app.beam"));
        assert!(!mix("/home/me/build/app/.git/index"));
        assert!(mix("/home/me/build/app/config/config.exs"));
        assert!(!mix("/elsewhere/lib/app.ex"));
        let libraries = |path: &str| relevant(Path::new(path), Kind::Libraries, root);
        assert!(libraries("/home/me/build/app/lib/app/ebin/app.beam"));
        assert!(!libraries("/home/me/build/app/lib/app/ebin/app.beam.tmp"));
    }

    /// A fresh directory, by its real path as watchers report it.
    fn scratch(name: &str) -> PathBuf {
        let path = std::env::temp_dir().join(format!("midgard-dev-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&path);
        std::fs::create_dir_all(&path).unwrap();
        std::fs::canonicalize(&path).unwrap()
    }

    #[test]
    fn counts_changes_of_content_only() {
        let root = scratch("sources");
        std::fs::create_dir_all(root.join("src")).unwrap();
        std::fs::write(root.join("src/app.erl"), "-module(app).").unwrap();
        std::fs::write(root.join("rebar.lock"), "[].").unwrap();
        let mut sources = Sources::new(Kind::Rebar3, root.clone());
        sources.record(std::slice::from_ref(&root));

        // rebar3 rewrites its lock file on every compile.
        std::fs::write(root.join("rebar.lock"), "[].").unwrap();
        assert!(!sources.changed(&root.join("rebar.lock")));
        std::fs::write(root.join("src/app.erl"), "-module(app). -export([]).").unwrap();
        assert!(sources.changed(&root.join("src/app.erl")));
        assert!(!sources.changed(&root.join("src/app.erl")));
        // sed -i writes a hidden file and renames it over the source.
        std::fs::write(root.join("src/.!123!app.erl"), "-module(app).").unwrap();
        assert!(!sources.changed(&root.join("src/.!123!app.erl")));
        std::fs::rename(root.join("src/.!123!app.erl"), root.join("src/app.erl")).unwrap();
        assert!(!sources.changed(&root.join("src/.!123!app.erl")));
        assert!(sources.changed(&root.join("src/app.erl")));
        // Build output never counts.
        std::fs::create_dir_all(root.join("_build/default/lib/app/ebin")).unwrap();
        std::fs::write(root.join("_build/default/lib/app/ebin/app.beam"), "FOR1").unwrap();
        assert!(!sources.changed(&root.join("_build/default/lib/app/ebin/app.beam")));
        assert!(!sources.changed(&root.join("_build")));
        // A directory moved in brings new files; moved out, it takes them.
        let outside = scratch("outside");
        std::fs::create_dir_all(outside.join("more")).unwrap();
        std::fs::write(outside.join("more/more.erl"), "-module(more).").unwrap();
        std::fs::rename(outside.join("more"), root.join("src/more")).unwrap();
        assert!(sources.changed(&root.join("src/more")));
        assert!(!sources.changed(&root.join("src/more")));
        std::fs::rename(root.join("src/more"), outside.join("more")).unwrap();
        assert!(sources.changed(&root.join("src/more")));
        std::fs::remove_file(root.join("src/app.erl")).unwrap();
        assert!(sources.changed(&root.join("src/app.erl")));
        std::fs::remove_dir_all(&root).unwrap();
        std::fs::remove_dir_all(&outside).unwrap();
    }

    #[test]
    fn forgets_beams_rebar3_would_think_current() {
        use std::time::{Duration, SystemTime};
        let root = scratch("stale");
        let ebin = root.join("_build/default/lib/app/ebin");
        std::fs::create_dir_all(&ebin).unwrap();
        std::fs::create_dir_all(root.join("src")).unwrap();
        let at = |path: &Path, time: SystemTime| {
            std::fs::write(path, "x").unwrap();
            std::fs::File::options().write(true).open(path).unwrap().set_modified(time).unwrap();
        };
        let second = SystemTime::UNIX_EPOCH + Duration::from_secs(1_800_000_000);
        let lib_dirs = [root.join("_build/default/lib"), root.join("_build/default/checkouts")];

        // Written in the same second as the edit: rebar3 would skip it.
        at(&ebin.join("same.beam"), second);
        at(&root.join("src/same.erl"), second + Duration::from_millis(600));
        // Written after the edit, by a build that had already read it.
        at(&ebin.join("during.beam"), second + Duration::from_secs(1));
        at(&root.join("src/during.erl"), second);
        // Older than the edit: rebar3 sees it is stale.
        at(&ebin.join("older.beam"), second);
        at(&root.join("src/older.erl"), second + Duration::from_secs(1));
        let changed: Vec<PathBuf> =
            ["same", "during", "older"].iter().map(|m| root.join(format!("src/{m}.erl"))).collect();
        forget_stale_beams(&lib_dirs, &changed);

        assert!(!ebin.join("same.beam").exists());
        assert!(!ebin.join("during.beam").exists());
        assert!(ebin.join("older.beam").exists());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn runs_each_projects_build() {
        assert_eq!(build_command(Kind::Mix, None).unwrap(), ["mix", "compile"]);
        assert_eq!(build_command(Kind::Rebar3, Some("prod")).unwrap(), ["rebar3", "as", "prod", "compile"]);
        assert_eq!(build_command(Kind::Gleam, None).unwrap(), ["gleam", "export", "erlang-shipment"]);
        assert_eq!(build_command(Kind::Libraries, None), None);
    }

    #[test]
    fn finds_build_tools_by_extension_in_path_order() {
        let root = std::env::temp_dir().join(format!("midgard-on-path-{}", std::process::id()));
        let (first, second) = (root.join("first"), root.join("second"));
        std::fs::create_dir_all(&first).unwrap();
        std::fs::create_dir_all(&second).unwrap();
        std::fs::write(first.join("mix.bat"), "").unwrap();
        std::fs::write(second.join("mix.exe"), "").unwrap();
        std::fs::write(second.join("rebar3.cmd"), "").unwrap();
        let path = std::env::join_paths([&first, &second]).unwrap();
        let extensions = ["exe", "bat", "cmd"];

        assert_eq!(on_path("mix", &path, &extensions), Some(first.join("mix.bat")));
        assert_eq!(on_path("rebar3", &path, &extensions), Some(second.join("rebar3.cmd")));
        assert_eq!(on_path("gleam", &path, &extensions), None);
        std::fs::remove_dir_all(&root).unwrap();
    }
}
