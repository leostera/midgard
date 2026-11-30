//! The safe API against a real Engine: settled notifications wake a parked
//! control thread, and every outcome a call can have comes back typed.
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Arc, Condvar, Mutex};
use std::time::Duration;

use libbeam::{Engine, EngineOptions, ErrorCode, IsolateOptions, OnLoad, VirtualTime};

fn fixture(name: &str) -> Vec<u8> {
    let out = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join("libbeam-fixtures");
    fs::create_dir_all(&out).unwrap();
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/fixtures").join(format!("{name}.erl"));
    let status = Command::new("erlc")
        .arg("+deterministic")
        .arg("-o")
        .arg(&out)
        .arg(&source)
        .status()
        .expect("erlc (OTP 29) must be on PATH to compile test fixtures");
    assert!(status.success(), "erlc failed for {}", source.display());
    fs::read(out.join(format!("{name}.beam"))).unwrap()
}

/// A host that only learns about settled calls from the callback.
#[derive(Default)]
struct Wakeups {
    count: Mutex<u64>,
    woken: Condvar,
}

impl Wakeups {
    fn seen(&self) -> u64 {
        *self.count.lock().unwrap()
    }
    fn sleep_past(&self, seen: u64) {
        let count = self.count.lock().unwrap();
        let (_count, timeout) =
            self.woken.wait_timeout_while(count, Duration::from_secs(10), |count| *count == seen).unwrap();
        assert!(!timeout.timed_out(), "no settled notification within 10 s");
    }
}

fn settle(wakeups: &Wakeups, call: &mut libbeam::Call) -> Result<Vec<u8>, libbeam::Error> {
    loop {
        let seen = wakeups.seen();
        if let Some(outcome) = call.poll() {
            return outcome.map(<[u8]>::to_vec);
        }
        wakeups.sleep_past(seen);
    }
}

#[test]
fn calls_settle_and_wake_the_host() {
    let beam = fixture("echo");
    let wakeups = Arc::new(Wakeups::default());
    let notify = Arc::clone(&wakeups);
    let mut engine = Engine::with_settled(EngineOptions { worker_threads: 2, ..EngineOptions::default() }, move || {
        *notify.count.lock().unwrap() += 1;
        notify.woken.notify_all();
    })
    .unwrap();

    let mut isolate = engine.create_isolate(&IsolateOptions::default()).unwrap();
    let refused = isolate.load_modules(&[b"not a BEAM"], OnLoad::Reject).unwrap_err();
    assert_eq!(refused.code, ErrorCode::InvalidBeam);
    assert!(refused.message.contains("stage="), "{refused}");
    isolate.load_modules(&[&beam], OnLoad::Reject).unwrap();

    let mut first = isolate.start("echo", "echo", b"ping").unwrap();
    assert_eq!(settle(&wakeups, &mut first).unwrap(), b"ping");
    assert_eq!(first.poll().unwrap().unwrap(), b"ping", "a settled call keeps its outcome");

    let mut crash = isolate.call("echo", "crash", b"").unwrap();
    assert_eq!(settle(&wakeups, &mut crash).unwrap_err().code, ErrorCode::Exception);

    let mut parked = isolate.call("echo", "park", b"").unwrap();
    assert!(parked.wait(Duration::from_millis(5)).is_none());
    parked.cancel().unwrap();
    assert_eq!(settle(&wakeups, &mut parked).unwrap_err().code, ErrorCode::Cancelled);

    let usage = isolate.resource_usage().unwrap();
    assert!(!usage.closed && usage.memory_current > 0);
    assert_eq!(isolate.advance_time(1).unwrap_err().code, ErrorCode::InvalidState);

    assert_eq!(engine.shutdown().unwrap_err().code, ErrorCode::Busy);
    drop((first, crash, parked));
    let mut reclamation = isolate.stop().unwrap();
    loop {
        let seen = wakeups.seen();
        if let Some(outcome) = reclamation.poll() {
            outcome.unwrap();
            break;
        }
        wakeups.sleep_past(seen);
    }
    drop(reclamation);
    drop(isolate);
    engine.shutdown().unwrap();
    assert!(wakeups.seen() > 0);
}

#[test]
fn isolates_can_opt_into_virtual_time() {
    let mut engine = Engine::new(EngineOptions::default()).unwrap();
    let mut isolate = engine
        .create_isolate(&IsolateOptions {
            memory_limit_bytes: Some(32 << 20),
            virtual_time: Some(VirtualTime { epoch_milliseconds: 946_684_800_000, auto_advance: false }),
            ..IsolateOptions::default()
        })
        .unwrap();
    isolate.advance_time(1_500).unwrap();
    assert_eq!(isolate.resource_usage().unwrap().memory_limit_bytes, 32 << 20);
    let mut reclamation = isolate.stop().unwrap();
    reclamation.wait(Duration::from_secs(10)).unwrap().unwrap();
    drop(reclamation);
    drop(isolate);
    engine.shutdown().unwrap();
}
