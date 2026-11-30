//! Where a project's compiled output lives, and where its toolchain's is.
//! `midgard pack` never compiles: these are the directories the project's
//! build tool, Elixir and OTP already filled.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use super::PackError;
use super::app::AppFile;

/// The build tool that compiled the project.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Mix,
    Rebar3,
    Gleam,
    /// Library directories named with `--lib`.
    Libraries,
}

impl Kind {
    pub fn as_str(self) -> &'static str {
        match self {
            Kind::Mix => "Mix",
            Kind::Rebar3 => "rebar3",
            Kind::Gleam => "Gleam",
            Kind::Libraries => "--lib",
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct ProjectOptions {
    /// The project directory.
    pub root: PathBuf,
    /// The application to pack, when the project doesn't say.
    pub app: Option<String>,
    /// The Mix environment or rebar3 profile.
    pub env: Option<String>,
    /// Library directories (each holding `<app>/ebin`), instead of a project.
    pub libs: Vec<PathBuf>,
}

/// A compiled project: its application and the directories that hold it and
/// its dependencies, each as `<dir>/<app>/ebin/<app>.app`.
#[derive(Debug, Clone)]
pub struct Project {
    pub kind: Kind,
    pub root: PathBuf,
    pub application: String,
    pub lib_dirs: Vec<PathBuf>,
    /// Mix's consolidated protocols, which replace every other copy.
    pub consolidated: Option<PathBuf>,
    /// The Gleam compiler's version, for Gleam projects.
    pub gleam_version: Option<String>,
}

fn project_error(message: impl Into<String>) -> PackError {
    PackError::Project(message.into())
}

impl Project {
    /// Finds a compiled project: [`Project::locate`], then requires its
    /// build output.
    pub fn detect(options: &ProjectOptions) -> Result<Project, PackError> {
        let project = Project::locate(options)?;
        project.require_built()?;
        Ok(project)
    }

    /// The application must be in the build output.
    pub fn require_built(&self) -> Result<(), PackError> {
        if self.lib_dirs.iter().any(|dir| dir.join(&self.application).join("ebin").is_dir()) {
            return Ok(());
        }
        let hint = match self.kind {
            Kind::Mix => "run `mix compile` first",
            Kind::Rebar3 => "run `rebar3 compile` first",
            Kind::Gleam => "run `gleam export erlang-shipment` first",
            Kind::Libraries => "pass the --lib directory that holds it",
        };
        let dirs: Vec<String> = self.lib_dirs.iter().map(|dir| dir.display().to_string()).collect();
        Err(project_error(format!("{} isn't built in {}; {hint}", self.application, dirs.join(", "))))
    }

    /// Works out the project's kind, application and directories, whether or
    /// not it has been built.
    pub fn locate(options: &ProjectOptions) -> Result<Project, PackError> {
        let root = &options.root;
        if !options.libs.is_empty() {
            return Project::libraries(root, options);
        }
        if root.join("mix.exs").is_file() {
            Project::mix(root, options)
        } else if root.join("rebar.config").is_file() {
            Project::rebar3(root, options)
        } else if root.join("gleam.toml").is_file() {
            Project::gleam(root, options)
        } else {
            Err(project_error(format!(
                "{} has no mix.exs, rebar.config or gleam.toml; pass --lib DIR for other layouts",
                root.display()
            )))
        }
    }

    fn mix(root: &Path, options: &ProjectOptions) -> Result<Project, PackError> {
        let application = match &options.app {
            Some(app) => app.clone(),
            None => {
                let text = read_text(&root.join("mix.exs"))?;
                mix_app_name(&text).ok_or_else(|| project_error("can't find `app: :name` in mix.exs; pass --app"))?
            }
        };
        let env = options.env.clone().or_else(|| std::env::var("MIX_ENV").ok()).unwrap_or_else(|| "dev".into());
        let lib = root.join("_build").join(&env).join("lib");
        let consolidated = Some(lib.join(&application).join("consolidated")).filter(|dir| dir.is_dir());
        Ok(Project {
            kind: Kind::Mix,
            root: root.to_owned(),
            application,
            lib_dirs: vec![lib],
            consolidated,
            gleam_version: None,
        })
    }

    fn rebar3(root: &Path, options: &ProjectOptions) -> Result<Project, PackError> {
        let application = match &options.app {
            Some(app) => app.clone(),
            None => rebar3_app_name(root)?,
        };
        let profile = options.env.clone().unwrap_or_else(|| "default".into());
        let build = root.join("_build").join(&profile);
        // Checkouts build into their own directory beside lib.
        let lib_dirs = vec![build.join("lib"), build.join("checkouts")];
        Ok(Project {
            kind: Kind::Rebar3,
            root: root.to_owned(),
            application,
            lib_dirs,
            consolidated: None,
            gleam_version: None,
        })
    }

    fn gleam(root: &Path, options: &ProjectOptions) -> Result<Project, PackError> {
        let application = match &options.app {
            Some(app) => app.clone(),
            None => {
                let text = read_text(&root.join("gleam.toml"))?;
                gleam_name(&text).ok_or_else(|| project_error("gleam.toml has no top-level name"))?
            }
        };
        let shipment = root.join("build").join("erlang-shipment");
        Ok(Project {
            kind: Kind::Gleam,
            root: root.to_owned(),
            application,
            lib_dirs: vec![shipment],
            consolidated: None,
            gleam_version: Some(gleam_version()?),
        })
    }

    fn libraries(root: &Path, options: &ProjectOptions) -> Result<Project, PackError> {
        let lib_dirs: Vec<PathBuf> = options.libs.iter().map(|dir| root.join(dir)).collect();
        for dir in &lib_dirs {
            if !dir.is_dir() {
                return Err(project_error(format!("--lib {} isn't a directory", dir.display())));
            }
        }
        let application = match &options.app {
            Some(app) => app.clone(),
            None => {
                let mut apps = Vec::new();
                for dir in &lib_dirs {
                    for entry in sorted_entries(dir)? {
                        if entry.join("ebin").is_dir() {
                            apps.push(entry.file_name().unwrap().to_string_lossy().into_owned());
                        }
                    }
                }
                match apps.as_slice() {
                    [only] => only.clone(),
                    _ => return Err(project_error("the --lib directories hold several applications; pass --app")),
                }
            }
        };
        Ok(Project {
            kind: Kind::Libraries,
            root: root.to_owned(),
            application,
            lib_dirs,
            consolidated: None,
            gleam_version: None,
        })
    }
}

/// `app: :name` from a `mix.exs`, as `mix new` writes it.
fn mix_app_name(text: &str) -> Option<String> {
    text.match_indices("app:").find_map(|(index, _)| {
        let rest = text[index + 4..].trim_start().strip_prefix(':')?;
        let name: String = rest.chars().take_while(|c| c.is_ascii_alphanumeric() || *c == '_').collect();
        name.starts_with(|c: char| c.is_ascii_lowercase()).then_some(name)
    })
}

/// The one `src/<app>.app.src` of a single-application rebar3 project.
fn rebar3_app_name(root: &Path) -> Result<String, PackError> {
    let src = root.join("src");
    let sources: Vec<PathBuf> = if src.is_dir() {
        sorted_entries(&src)?.into_iter().filter(|path| path.to_string_lossy().ends_with(".app.src")).collect()
    } else {
        Vec::new()
    };
    let [source] = sources.as_slice() else {
        return Err(project_error("expected exactly one src/*.app.src; pass --app"));
    };
    let app =
        AppFile::parse(&read_text(source)?).map_err(|error| project_error(format!("{}: {error}", source.display())))?;
    Ok(app.name)
}

/// The top-level `name = "..."` of a `gleam.toml`.
fn gleam_name(text: &str) -> Option<String> {
    for line in text.lines() {
        let line = line.trim();
        if line.starts_with('[') {
            return None;
        }
        if let Some(value) = line.strip_prefix("name").map(str::trim_start).and_then(|rest| rest.strip_prefix('=')) {
            return Some(value.trim().trim_matches('"').to_owned());
        }
    }
    None
}

fn gleam_version() -> Result<String, PackError> {
    let output = Command::new("gleam")
        .arg("--version")
        .output()
        .map_err(|error| project_error(format!("can't run `gleam --version`: {error}")))?;
    let text = String::from_utf8_lossy(&output.stdout);
    // "gleam 1.13.0"
    text.split_whitespace()
        .nth(1)
        .filter(|_| output.status.success())
        .map(str::to_owned)
        .ok_or_else(|| project_error(format!("unexpected `gleam --version` output {text:?}")))
}

// ------------------------------------------------------------------ toolchain

#[derive(Debug, Clone, Default)]
pub struct ToolchainOptions {
    /// OTP's root directory (`code:root_dir()`), instead of asking `erl`.
    pub otp_root: Option<PathBuf>,
    /// Elixir's home (holding `lib/elixir/ebin`), instead of finding `elixir`.
    pub elixir_root: Option<PathBuf>,
}

/// The OTP and Elixir that provide modules a project doesn't ship itself.
#[derive(Debug, Clone)]
pub struct Toolchain {
    /// `<root>/lib`, holding `<app>-<vsn>/ebin`.
    pub otp_lib: PathBuf,
    pub otp_release: String,
    /// `<home>/lib`, holding `<app>/ebin`, when Elixir is installed.
    pub elixir_lib: Option<PathBuf>,
    pub elixir_version: Option<String>,
}

fn toolchain_error(message: impl Into<String>) -> PackError {
    PackError::Toolchain(message.into())
}

impl Toolchain {
    pub fn discover(options: &ToolchainOptions) -> Result<Toolchain, PackError> {
        let otp_root = match &options.otp_root {
            Some(root) => root.clone(),
            None => otp_root_from_erl()?,
        };
        let otp_release = otp_release(&otp_root)?;
        let elixir_home = match &options.elixir_root {
            Some(home) => {
                if !home.join("lib/elixir/ebin/elixir.app").is_file() {
                    return Err(toolchain_error(format!("{} has no lib/elixir/ebin/elixir.app", home.display())));
                }
                Some(home.clone())
            }
            None => elixir_home_from_path(),
        };
        let elixir_version = match &elixir_home {
            Some(home) => {
                let path = home.join("lib/elixir/ebin/elixir.app");
                let app = AppFile::parse(&read_text(&path)?)
                    .map_err(|error| toolchain_error(format!("{}: {error}", path.display())))?;
                Some(app.vsn)
            }
            None => None,
        };
        Ok(Toolchain {
            otp_lib: otp_root.join("lib"),
            otp_release,
            elixir_lib: elixir_home.map(|home| home.join("lib")),
            elixir_version,
        })
    }
}

fn otp_root_from_erl() -> Result<PathBuf, PackError> {
    let output = Command::new("erl")
        .args(["-noshell", "-eval", "io:format(\"~s\", [code:root_dir()]), halt()."])
        .output()
        .map_err(|error| toolchain_error(format!("can't run `erl` to find OTP: {error}; pass --otp-root")))?;
    let root = String::from_utf8_lossy(&output.stdout).trim().to_owned();
    if !output.status.success() || root.is_empty() {
        return Err(toolchain_error("`erl` didn't report its root directory; pass --otp-root"));
    }
    Ok(PathBuf::from(root))
}

/// The OTP release: the one `releases/start_erl.data` (`<erts vsn> <release>`)
/// names for `erl` to boot, or else the only `releases/<release>` holding
/// `OTP_VERSION`. OTP's Windows installer doesn't write `start_erl.data`.
fn otp_release(root: &Path) -> Result<String, PackError> {
    let releases = root.join("releases");
    let start = releases.join("start_erl.data");
    if start.is_file() {
        return read_text(&start)?
            .split_whitespace()
            .nth(1)
            .map(str::to_owned)
            .ok_or_else(|| toolchain_error(format!("unexpected contents in {}", start.display())));
    }
    let not_otp = || toolchain_error(format!("{} isn't an OTP root", root.display()));
    let entries = sorted_entries(&releases).map_err(|_| not_otp())?;
    let mut found = entries
        .iter()
        .filter(|dir| dir.join("OTP_VERSION").is_file())
        .filter_map(|dir| dir.file_name()?.to_str().map(str::to_owned));
    match (found.next(), found.next()) {
        (Some(release), None) => Ok(release),
        (Some(_), Some(_)) => Err(toolchain_error(format!(
            "{} holds several OTP releases and no releases/start_erl.data to pick one",
            root.display()
        ))),
        (None, _) => Err(not_otp()),
    }
}

/// Elixir's home, found the way the `elixir` script finds it: resolve the
/// script's symlinks, then go up from its `bin` directory.
fn elixir_home_from_path() -> Option<PathBuf> {
    let names: &[&str] = if cfg!(windows) { &["elixir.bat"] } else { &["elixir"] };
    let paths = std::env::var_os("PATH")?;
    std::env::split_paths(&paths)
        .flat_map(|dir| names.iter().map(move |name| dir.join(name)))
        .find(|candidate| candidate.is_file())
        .and_then(|script| fs::canonicalize(script).ok())
        .and_then(|script| Some(script.parent()?.parent()?.to_owned()))
        .filter(|home| home.join("lib/elixir/ebin/elixir.app").is_file())
}

// ---------------------------------------------------------------------- files

pub(super) fn read_text(path: &Path) -> Result<String, PackError> {
    fs::read_to_string(path).map_err(|source| PackError::Io { path: path.to_owned(), source })
}

/// A directory's entries, sorted, so packing never depends on readdir order.
pub(super) fn sorted_entries(dir: &Path) -> Result<Vec<PathBuf>, PackError> {
    let io = |source| PackError::Io { path: dir.to_owned(), source };
    let mut entries = Vec::new();
    for entry in fs::read_dir(dir).map_err(io)? {
        entries.push(entry.map_err(io)?.path());
    }
    entries.sort();
    Ok(entries)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_application_names() {
        let mix = "defmodule X.MixProject do\n  def project do\n    [\n      app: :hello_worker,\n      version: \"0.1.0\"\n    ]\n  end\nend\n";
        assert_eq!(mix_app_name(mix).as_deref(), Some("hello_worker"));
        assert_eq!(mix_app_name("[app: Foo]"), None);
        let toml = "name = \"gleam_worker\"\nversion = \"0.1.0\"\n\n[dependencies]\nname = \"other\"\n";
        assert_eq!(gleam_name(toml).as_deref(), Some("gleam_worker"));
        assert_eq!(gleam_name("[package]\nname = \"x\"\n"), None);
    }

    #[test]
    fn finds_the_otp_release_with_or_without_start_erl_data() {
        let root = tempfile::tempdir().unwrap();
        let releases = root.path().join("releases");
        fs::create_dir_all(releases.join("29")).unwrap();
        assert!(otp_release(root.path()).unwrap_err().to_string().contains("isn't an OTP root"));

        // As OTP's Windows installer leaves it.
        fs::write(releases.join("29/OTP_VERSION"), "29.1.3\n").unwrap();
        assert_eq!(otp_release(root.path()).unwrap(), "29");

        fs::create_dir_all(releases.join("28")).unwrap();
        fs::write(releases.join("28/OTP_VERSION"), "28.3\n").unwrap();
        assert!(otp_release(root.path()).unwrap_err().to_string().contains("several OTP releases"));

        // As OTP's Install script leaves it.
        fs::write(releases.join("start_erl.data"), "17.1.1 29\n").unwrap();
        assert_eq!(otp_release(root.path()).unwrap(), "29");
    }
}
