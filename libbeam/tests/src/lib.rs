// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! What libbeam's tests share (RFD0009): where fixtures and test programs
//! are, how to run a program or OTP's `erl`, and the `c_test!` declaration
//! that runs one C test program as one Cargo test.
//!
//! Tests need OTP 29 on the PATH (oracles run `erl` and `escript`) and, for
//! the hello_worker bundle, Elixir. They never need the network.

use std::ffi::{OsStr, OsString};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitStatus, Stdio};
use std::time::{Duration, Instant};

/// The repository root. Not canonicalized: on Windows that gives a verbatim
/// `\\?\` path, which erl and clang-cl don't take.
pub fn repository() -> &'static Path {
    Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(2).expect("libbeam/tests is inside the repository")
}

/// A file in the repository, by its path from the root.
pub fn source(relative: &str) -> PathBuf {
    repository().join(relative)
}

/// A file `cargo run -p libbeam-regen` writes to libbeam/tests/generated/.
pub fn generated(relative: &str) -> PathBuf {
    source(&format!("libbeam/tests/generated/{relative}"))
}

/// A compiled fixture: `fixture("abs_slice")` or `fixture("probe_a/probe")`.
pub fn fixture(name: &str) -> PathBuf {
    generated(&format!("{name}.beam"))
}

/// A fixture's bytes.
pub fn beam(name: &str) -> Vec<u8> {
    let path = fixture(name);
    std::fs::read(&path).unwrap_or_else(|e| panic!("cannot read {}: {e}", path.display()))
}

/// A C or C++ test program build.rs compiled.
pub fn program(name: &str) -> PathBuf {
    let directory = Path::new(env!("LIBBEAM_TEST_PROGRAMS"));
    let path = directory.join(format!("{name}{}", std::env::consts::EXE_SUFFIX));
    if path.is_file() { path } else { directory.join(format!("{name}.so")) }
}

/// Whether libbeam was built with a sanitizer (LIBBEAM_SANITIZE), which makes
/// timing meaningless.
pub const SANITIZED: bool = matches!(env!("LIBBEAM_TEST_SANITIZED").as_bytes(), b"1");

/// How long one program may run before it counts as hung.
pub const TIMEOUT: Duration = Duration::from_secs(300);

/// What a finished process printed and how it ended.
pub struct Run {
    pub status: ExitStatus,
    pub stdout: String,
    pub stderr: String,
}

impl Run {
    pub fn success(&self) -> bool {
        self.status.success()
    }

    /// Both streams, for assertion messages.
    pub fn output(&self) -> String {
        format!("{}\n--- stdout ---\n{}\n--- stderr ---\n{}", self.status, self.stdout, self.stderr)
    }
}

/// Runs `command` to completion, killing it after `TIMEOUT`. Programs see the
/// repository root as LIBBEAM_TEST_ROOT, and OTP runs single-threaded.
pub fn run(command: &mut Command) -> Run {
    command
        .env("LIBBEAM_TEST_ROOT", repository())
        .env("ERL_FLAGS", "+S 1:1 +SDcpu 1:1 +SDio 1 +A 0")
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    let mut child = command.spawn().unwrap_or_else(|e| panic!("cannot run {command:?}: {e}"));
    let mut stdout = child.stdout.take().expect("piped");
    let mut stderr = child.stderr.take().expect("piped");
    let out = std::thread::spawn(move || {
        let mut text = Vec::new();
        let _ = stdout.read_to_end(&mut text);
        text
    });
    let err = std::thread::spawn(move || {
        let mut text = Vec::new();
        let _ = stderr.read_to_end(&mut text);
        text
    });
    let started = Instant::now();
    let status = loop {
        if let Some(status) = child.try_wait().expect("waitable") {
            break status;
        }
        if started.elapsed() > TIMEOUT {
            let _ = child.kill();
            panic!("{command:?} ran longer than {TIMEOUT:?}");
        }
        std::thread::sleep(Duration::from_millis(5));
    };
    let lossy = |bytes: Vec<u8>| String::from_utf8_lossy(&bytes).into_owned();
    Run { status, stdout: lossy(out.join().expect("reader")), stderr: lossy(err.join().expect("reader")) }
}

/// Runs a test program with `args`.
pub fn run_program<S: AsRef<OsStr>>(name: &str, args: &[S]) -> Run {
    run(Command::new(program(name)).args(args))
}

/// Runs a test program and fails the test unless it exits 0.
pub fn check_program(name: &str, args: &[OsString]) {
    let run = run_program(name, args);
    assert!(run.success(), "{name} {args:?} failed: {}", run.output());
}

/// Runs OTP's `erl` from the PATH.
pub fn erl<S: AsRef<OsStr>>(args: &[S]) -> Run {
    run(Command::new("erl").args(args))
}

/// Runs OTP's `escript` from the PATH.
pub fn escript<S: AsRef<OsStr>>(args: &[S]) -> Run {
    run(Command::new("escript").args(args))
}

/// The lines of `text` that start with one of `prefixes`, sorted.
pub fn selected_lines(text: &str, prefixes: &[&str]) -> Vec<String> {
    let mut lines: Vec<String> =
        text.lines().filter(|line| prefixes.iter().any(|p| line.starts_with(p))).map(String::from).collect();
    lines.sort();
    lines
}

/// Declares a test that runs a C or C++ test program and expects exit 0.
///
/// ```ignore
/// c_test!(core_executor_native_lifetime, "core_executor_test");
/// c_test!(a_executable_admission, "core_code_test", "--admit", fixture("probe_a/probe"));
/// c_test!(unix boundary_probe, "codec_test", program("bridge"));  // POSIX only
/// ```
#[macro_export]
macro_rules! c_test {
    (unix $name:ident, $program:literal $(, $arg:expr)* $(,)?) => {
        #[cfg(unix)]
        $crate::c_test!($name, $program $(, $arg)*);
    };
    ($name:ident, $program:literal $(, $arg:expr)* $(,)?) => {
        #[test]
        fn $name() {
            $crate::check_program($program, &[$(::std::ffi::OsString::from($arg)),*]);
        }
    };
}

/// External term format, for building call inputs.
pub mod etf {
    pub const VERSION: u8 = 131;

    pub fn atom(bytes: &mut Vec<u8>, name: &str) {
        assert!(!name.is_empty() && name.len() <= 255, "invalid test atom {name:?}");
        bytes.push(119); // SMALL_ATOM_UTF8_EXT
        bytes.push(name.len() as u8);
        bytes.extend_from_slice(name.as_bytes());
    }

    /// `{Function, Mode, 7}`: what the BIF contract fixtures take.
    pub fn contract_request(function: &str, mode: &str) -> Vec<u8> {
        let mut bytes = vec![VERSION, 104, 3]; // small tuple of three
        atom(&mut bytes, function);
        atom(&mut bytes, mode);
        bytes.extend_from_slice(&[97, 7]); // SMALL_INTEGER_EXT 7: an opaque seed
        bytes
    }
}

/// Driving libbeam through its Rust bindings, which call the C API.
pub mod engine {
    use libbeam::{Call, Engine, EngineOptions, Error, Isolate, IsolateOptions, OnLoad};
    use std::time::Duration;

    /// How long a call or a reclamation may take before the test fails.
    pub const DEADLINE: Duration = Duration::from_secs(10);

    pub fn engine() -> Engine {
        Engine::new(EngineOptions::default()).unwrap_or_else(|e| panic!("cannot create an Engine: {e}"))
    }

    pub fn isolate(engine: &Engine) -> Isolate {
        engine.create_isolate(&IsolateOptions::default()).unwrap_or_else(|e| panic!("cannot create an Isolate: {e}"))
    }

    pub fn load(isolate: &mut Isolate, modules: &[&[u8]]) {
        isolate.load_modules(modules, OnLoad::Reject).unwrap_or_else(|e| panic!("cannot load modules: {e}"));
    }

    /// The call's outcome, failing the test if it doesn't settle in time.
    pub fn settle(call: &mut Call) -> Result<Vec<u8>, Error> {
        match call.wait(DEADLINE) {
            Some(outcome) => outcome.map(<[u8]>::to_vec),
            None => panic!("the call didn't settle within {DEADLINE:?}"),
        }
    }

    /// The call's result, failing the test on an error.
    pub fn ok(call: &mut Call) -> Vec<u8> {
        settle(call).unwrap_or_else(|e| panic!("the call failed: {e}"))
    }

    /// The call's error, failing the test on a result.
    pub fn error(call: &mut Call) -> Error {
        match settle(call) {
            Ok(result) => panic!("the call returned {:?} instead of failing", String::from_utf8_lossy(&result)),
            Err(error) => error,
        }
    }

    /// Stops the Isolate, waits for it to be reclaimed, and checks that it
    /// is closed and holds no memory.
    pub fn reclaim(isolate: &mut Isolate) {
        let mut reclamation = isolate.stop().unwrap_or_else(|e| panic!("cannot stop the Isolate: {e}"));
        match reclamation.wait(DEADLINE) {
            Some(Ok(())) => {}
            Some(Err(e)) => panic!("reclamation failed: {e}"),
            None => panic!("reclamation took longer than {DEADLINE:?}"),
        }
        let usage = isolate.resource_usage().unwrap_or_else(|e| panic!("cannot read resource usage: {e}"));
        assert!(usage.closed, "a reclaimed Isolate is closed");
        assert_eq!(usage.memory_current, 0, "a reclaimed Isolate holds no memory");
    }

    /// Shuts the Engine down; every Isolate, call and reclamation must be gone.
    pub fn shutdown(mut engine: Engine) {
        engine.shutdown().unwrap_or_else(|e| panic!("cannot shut the Engine down: {e}"));
    }
}

/// A code directory holding only `modules` (fixture names, as for
/// [`fixture`]), so that OTP's code path sees exactly what a test declares:
/// libbeam/tests/generated also holds fixtures named after OTP modules, such
/// as `os`, that must not shadow them.
pub fn code_path(modules: &[&str]) -> tempfile::TempDir {
    let directory = tempfile::Builder::new().prefix("libbeam-oracle-").tempdir().expect("a temporary directory");
    for module in modules {
        let from = fixture(module);
        let name = from.file_name().expect("a file name");
        std::fs::copy(&from, directory.path().join(name))
            .unwrap_or_else(|e| panic!("cannot copy {}: {e}", from.display()));
    }
    directory
}
