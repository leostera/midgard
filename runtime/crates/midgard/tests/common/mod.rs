//! Library directories laid out as rebar3 and Gleam leave them, compiled
//! from tests/fixtures/pack with erlc.

#![allow(dead_code)]

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};

use midgard::pack::PackOptions;
use midgard::pack::project::ProjectOptions;

pub fn scratch(prefix: &str) -> PathBuf {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!(
        "{prefix}-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

/// Compiles a fixture into `out`, with erlc's `-D` defines.
pub fn compile(source: &str, out: &Path, defines: &[&str]) {
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures/pack").join(format!("{source}.erl"));
    std::fs::create_dir_all(out).unwrap();
    let status = Command::new("erlc")
        .arg("+deterministic")
        .args(defines)
        .arg("-o")
        .arg(out)
        .arg(&path)
        .status()
        .expect("erlc (OTP 29) must be on PATH to compile the test applications");
    assert!(status.success(), "erlc failed for {}", path.display());
}

/// Compiles fixtures into `<lib>/<app>/ebin` and writes its `.app` file.
pub fn application(lib: &Path, app: &str, vsn: &str, sources: &[&str], listed: &[&str], needs: &[&str]) {
    let ebin = lib.join(app).join("ebin");
    for source in sources {
        compile(source, &ebin, &[]);
    }
    let app_file = format!(
        "{{application, {app}, [{{vsn, \"{vsn}\"}}, {{modules, [{}]}}, {{applications, [kernel, stdlib{}]}}]}}.\n",
        listed.join(", "),
        needs.iter().map(|need| format!(", {need}")).collect::<String>()
    );
    std::fs::write(ebin.join(format!("{app}.app")), app_file).unwrap();
}

/// demo (demo, demo_util; stray is compiled but unlisted) needs dep. demo
/// answers every request with dep's name reversed: "hello".
pub fn demo_project(prefix: &str) -> PathBuf {
    let root = scratch(prefix);
    let lib = root.join("lib");
    application(&lib, "demo", "0.1.0", &["demo", "demo_util", "stray"], &["demo", "demo_util"], &["dep"]);
    application(&lib, "dep", "2.0.0", &["dep"], &["dep"], &[]);
    root
}

pub fn options(root: &Path, app: &str) -> PackOptions {
    PackOptions {
        project: ProjectOptions { root: root.to_owned(), app: Some(app.into()), env: None, libs: vec!["lib".into()] },
        output: Some(root.join(format!("{app}.midgard"))),
        ..PackOptions::default()
    }
}
