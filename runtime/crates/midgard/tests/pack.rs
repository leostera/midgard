//! `midgard pack` end to end: library directories laid out as rebar3 and
//! Gleam leave them, compiled with erlc, packed against the installed OTP,
//! and checked by loading the result into libbeam. Also reads every module
//! and application file of the installed OTP, and Elixir's when present.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};

use midgard::config::{WorkerConfig, WorkerSettings};
use midgard::pack::app::AppFile;
use midgard::pack::beam::Beam;
use midgard::pack::project::{ProjectOptions, Toolchain, ToolchainOptions};
use midgard::pack::{self, PackError, PackOptions};
use midgard::serve;

fn scratch() -> PathBuf {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR"))
        .join(format!("pack-{}-{}", std::process::id(), NEXT.fetch_add(1, Ordering::Relaxed)));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

/// Compiles fixtures into `<lib>/<app>/ebin` and writes its `.app` file.
fn application(lib: &Path, app: &str, vsn: &str, sources: &[&str], listed: &[&str], needs: &[&str]) {
    let ebin = lib.join(app).join("ebin");
    std::fs::create_dir_all(&ebin).unwrap();
    for source in sources {
        let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/pack").join(format!("{source}.erl"));
        let status = Command::new("erlc")
            .arg("+deterministic")
            .arg("-o")
            .arg(&ebin)
            .arg(&path)
            .status()
            .expect("erlc (OTP 29) must be on PATH to compile the test applications");
        assert!(status.success(), "erlc failed for {}", path.display());
    }
    let app_file = format!(
        "{{application, {app}, [{{vsn, \"{vsn}\"}}, {{modules, [{}]}}, {{applications, [kernel, stdlib{}]}}]}}.\n",
        listed.join(", "),
        needs.iter().map(|need| format!(", {need}")).collect::<String>()
    );
    std::fs::write(ebin.join(format!("{app}.app")), app_file).unwrap();
}

/// demo (demo, demo_util; stray is compiled but unlisted) needs dep.
fn demo_project() -> PathBuf {
    let root = scratch();
    let lib = root.join("lib");
    application(&lib, "demo", "0.1.0", &["demo", "demo_util", "stray"], &["demo", "demo_util"], &["dep"]);
    application(&lib, "dep", "2.0.0", &["dep"], &["dep"], &[]);
    root
}

fn options(root: &Path, app: &str) -> PackOptions {
    PackOptions {
        project: ProjectOptions { root: root.to_owned(), app: Some(app.into()), env: None, libs: vec!["lib".into()] },
        output: Some(root.join(format!("{app}.midgard"))),
        ..PackOptions::default()
    }
}

#[tokio::test(flavor = "multi_thread")]
async fn packs_applications_and_what_they_reach() {
    let root = demo_project();
    let packed = pack::pack(&options(&root, "demo")).unwrap();
    let manifest = &packed.manifest;

    let owner = |module: &str| manifest.modules.iter().find(|m| m.name.as_str() == module).map(|m| m.owner.as_str());
    assert_eq!(owner("demo"), Some("demo"));
    assert_eq!(owner("demo_util"), Some("demo"));
    assert_eq!(owner("dep"), Some("dep"));
    assert_eq!(owner("lists"), Some("stdlib"), "OTP modules the project calls ship");
    assert_eq!(owner("stray"), None, "modules the .app doesn't list stay behind");
    assert_eq!(owner("erlang"), None, "erlang is native in libbeam");
    assert_eq!(owner("gen_server"), None, "unreached OTP modules stay behind");
    assert_eq!(manifest.entrypoint.module.as_str(), "demo", "the entry defaults to the application's name");
    assert_eq!(manifest.entrypoint.function.as_str(), "handle");

    let raw: serde_json::Value =
        serde_json::from_slice(&std::fs::read(packed.path.join("manifest.json")).unwrap()).unwrap();
    let dep = raw["dependencies"].as_array().unwrap().iter().find(|d| d["app"] == "dep").unwrap();
    assert_eq!(dep["version"], "2.0.0");
    assert_eq!(dep["modules"], serde_json::json!(["dep"]));

    for record in &manifest.modules {
        let bytes = std::fs::read(packed.path.join("modules").join(format!("{}.beam", record.name))).unwrap();
        let beam = Beam::parse(bytes).unwrap();
        assert!(beam.chunk(b"Dbgi").is_none() && beam.chunk(b"Docs").is_none(), "{} is stripped", record.name);
        assert!(beam.chunk(b"Code").is_some());
    }

    let worker = WorkerConfig { name: "demo".parse().unwrap(), artifact: packed.path.clone(), settings: WorkerSettings::default() };
    let checked = serve::check_workers(&[worker], 2).await.unwrap().pop().unwrap();
    let report = checked.outcome.expect("libbeam loads the packed artifact and its probe answers");
    assert!(report.probe_ms.is_some());
}

#[test]
fn names_what_is_missing() {
    let root = scratch();
    application(&root.join("lib"), "needy", "0.1.0", &["needy"], &["needy"], &[]);
    let error = pack::pack(&options(&root, "needy")).unwrap_err();
    assert!(error.to_string().contains("needy needs module nowhere"), "{error}");

    let root = demo_project();
    std::fs::remove_dir_all(root.join("lib/dep")).unwrap();
    let error = pack::pack(&options(&root, "demo")).unwrap_err();
    assert!(error.to_string().contains("demo needs application dep"), "{error}");

    let root = demo_project();
    let mut wrong_entry = options(&root, "demo");
    wrong_entry.entry = Some("dep".into());
    let error = pack::pack(&wrong_entry).unwrap_err();
    assert!(matches!(error, PackError::Entrypoint(_)) && error.to_string().contains("belongs to dep"), "{error}");
}

#[test]
fn packs_the_same_bytes_twice() {
    let root = demo_project();
    let first = pack::pack(&options(&root, "demo")).unwrap();
    let mut again = options(&root, "demo");
    again.output = Some(root.join("again.midgard"));
    let second = pack::pack(&again).unwrap();
    let read = |path: &Path| std::fs::read(path.join("manifest.json")).unwrap();
    assert_eq!(read(&first.path), read(&second.path));
    assert_eq!(first.manifest.version(), second.manifest.version());
}

#[test]
fn replaces_only_artifacts() {
    let root = demo_project();
    let output = root.join("demo.midgard");
    std::fs::create_dir_all(&output).unwrap();
    std::fs::write(output.join("notes.txt"), "mine").unwrap();
    let error = pack::pack(&options(&root, "demo")).unwrap_err();
    assert!(error.to_string().contains("isn't an artifact"), "{error}");
    assert!(output.join("notes.txt").exists());

    std::fs::remove_dir_all(&output).unwrap();
    pack::pack(&options(&root, "demo")).unwrap();
    pack::pack(&options(&root, "demo")).expect("an artifact is replaced");
}

fn toolchain() -> Toolchain {
    Toolchain::discover(&ToolchainOptions::default()).expect("erl (OTP 29) must be on PATH")
}

fn ebins(lib: &Path) -> Vec<PathBuf> {
    let mut dirs: Vec<PathBuf> =
        std::fs::read_dir(lib).unwrap().map(|e| e.unwrap().path().join("ebin")).filter(|p| p.is_dir()).collect();
    dirs.sort();
    dirs
}

fn files(dir: &Path, extension: &str) -> Vec<PathBuf> {
    let mut files: Vec<PathBuf> = std::fs::read_dir(dir)
        .unwrap()
        .map(|e| e.unwrap().path())
        .filter(|p| p.extension().is_some_and(|e| e == extension))
        .collect();
    files.sort();
    files
}

/// The reader handles everything OTP and Elixir ship: names, imports,
/// exports and literals, before and after stripping.
#[test]
fn reads_every_module_otp_and_elixir_ship() {
    let toolchain = toolchain();
    let mut libs = vec![toolchain.otp_lib.clone()];
    libs.extend(toolchain.elixir_lib.clone());
    let mut count = 0;
    for lib in libs {
        for ebin in ebins(&lib) {
            for path in files(&ebin, "beam") {
                let beam = Beam::parse(std::fs::read(&path).unwrap()).unwrap();
                let atoms = beam.atoms().unwrap_or_else(|e| panic!("{}: {e}", path.display()));
                assert_eq!(atoms[0], path.file_stem().unwrap().to_string_lossy(), "{}", path.display());
                let imports = beam.imports(&atoms).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
                beam.exports(&atoms).unwrap_or_else(|e| panic!("{}: {e}", path.display()));
                beam.literals().unwrap_or_else(|e| panic!("{}: {e}", path.display()));
                let stripped = Beam::parse(beam.strip()).unwrap();
                assert_eq!(stripped.imports(&stripped.atoms().unwrap()).unwrap(), imports);
                count += 1;
            }
        }
    }
    assert!(count > 1000, "read {count} modules");
}

#[test]
fn parses_every_app_file_otp_and_elixir_ship() {
    let toolchain = toolchain();
    let mut libs = vec![toolchain.otp_lib.clone()];
    libs.extend(toolchain.elixir_lib.clone());
    let mut count = 0;
    for lib in libs {
        for ebin in ebins(&lib) {
            for path in files(&ebin, "app") {
                let app = AppFile::parse(&std::fs::read_to_string(&path).unwrap())
                    .unwrap_or_else(|e| panic!("{}: {e}", path.display()));
                assert_eq!(format!("{}.app", app.name), path.file_name().unwrap().to_string_lossy());
                // Some applications, like erl_interface, are C libraries with no modules.
                assert!(!app.vsn.is_empty(), "{}", path.display());
                count += 1;
            }
        }
    }
    assert!(count > 20, "parsed {count} application files");
}
