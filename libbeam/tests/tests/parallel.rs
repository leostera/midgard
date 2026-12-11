// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! An Engine runs different Isolates in parallel, each on one worker at a
//! time. The timing checks compare runs on the same machine, and are skipped
//! under a sanitizer. The tests here take turns, so none loads the cores
//! another is timing.

use libbeam::{Call, Engine, EngineOptions, Isolate};
use libbeam_tests::engine::{load, shutdown};
use libbeam_tests::{SANITIZED, beam};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

const DEADLINE: Duration = Duration::from_secs(60);

/// Held for a whole test.
fn alone() -> std::sync::MutexGuard<'static, ()> {
    static TURN: Mutex<()> = Mutex::new(());
    TURN.lock().unwrap_or_else(|poisoned| poisoned.into_inner())
}

fn engine_with(workers: u32) -> Engine {
    Engine::new(EngineOptions {
        // spin is long on purpose
        invocation_work_limit: 1_000_000_000_000,
        worker_threads: workers,
        ..EngineOptions::default()
    })
    .unwrap()
}

fn isolate(engine: &Engine) -> Isolate {
    let mut isolate = libbeam_tests::engine::isolate(engine);
    load(&mut isolate, &[&beam("parallel_work")]);
    isolate
}

fn wait(mut call: Call) -> String {
    match call.wait(DEADLINE) {
        Some(Ok(bytes)) => String::from_utf8(bytes.to_vec()).unwrap(),
        Some(Err(error)) => panic!("the call failed: {error}"),
        None => panic!("the call didn't settle within {DEADLINE:?}"),
    }
}

fn start(isolate: &mut Isolate, function: &str) -> String {
    wait(isolate.start("parallel_work", function, &[]).unwrap())
}

fn call(isolate: &mut Isolate, function: &str, input: &str) -> Call {
    isolate.call("parallel_work", function, input.as_bytes()).unwrap()
}

fn stop(isolate: &mut Isolate) {
    let mut reclamation = isolate.stop().unwrap();
    assert!(matches!(reclamation.wait(DEADLINE), Some(Ok(()))), "reclamation");
}

fn cores() -> usize {
    std::thread::available_parallelism().map_or(1, |n| n.get())
}

/// Wall time for `count` round trips between two threads that wake each
/// other through a condition variable: what this machine charges for the two
/// wakeups a blocking call needs, with no engine in between.
fn wakeup_round_trips(count: u32) -> Duration {
    let state = Arc::new((Mutex::new((0u32, 0u32)), Condvar::new()));
    let peer = {
        let state = Arc::clone(&state);
        std::thread::spawn(move || {
            let (lock, woken) = &*state;
            let mut guard = lock.lock().unwrap();
            while guard.1 < count {
                guard = woken.wait_while(guard, |(sent, answered)| sent <= answered).unwrap();
                guard.1 += 1;
                woken.notify_all();
            }
        })
    };
    let began = Instant::now();
    {
        let (lock, woken) = &*state;
        let mut guard = lock.lock().unwrap();
        for _ in 0..count {
            guard.0 += 1;
            woken.notify_all();
            guard = woken.wait_while(guard, |(sent, answered)| answered != sent).unwrap();
        }
    }
    let elapsed = began.elapsed();
    peer.join().unwrap();
    elapsed
}

/// How late this machine's most precise timer fires for a 20 ms wait, at the
/// median of ten: on Darwin a one-shot NOTE_CRITICAL kqueue timer, the one
/// libbeam's workers wait on, and elsewhere a sleep. A quiet machine answers
/// tens of microseconds; a shared CI virtual machine, milliseconds.
fn host_timer_lateness() -> Duration {
    let mut late: Vec<Duration> = (0..10)
        .map(|_| {
            let began = Instant::now();
            precise_sleep(Duration::from_millis(20));
            began.elapsed().saturating_sub(Duration::from_millis(20))
        })
        .collect();
    late.sort_unstable();
    late[5]
}

#[cfg(target_os = "macos")]
fn precise_sleep(duration: Duration) {
    // SAFETY: a private kqueue, one change and one event, both initialized.
    unsafe {
        let queue = libc::kqueue();
        assert!(queue >= 0, "kqueue failed");
        let mut change: libc::kevent = std::mem::zeroed();
        change.ident = 1;
        change.filter = libc::EVFILT_TIMER;
        change.flags = libc::EV_ADD | libc::EV_ONESHOT;
        change.fflags = libc::NOTE_CRITICAL | libc::NOTE_NSECONDS;
        change.data = duration.as_nanos() as isize;
        let mut event: libc::kevent = std::mem::zeroed();
        assert_eq!(libc::kevent(queue, &change, 1, &mut event, 1, std::ptr::null()), 1);
        libc::close(queue);
    }
}

#[cfg(not(target_os = "macos"))]
fn precise_sleep(duration: Duration) {
    std::thread::sleep(duration);
}

/// Wall time for `count` Isolates to each spin `iterations` at once.
fn spin_together(workers: u32, count: usize, iterations: &str) -> Duration {
    let engine = engine_with(workers);
    let elapsed;
    {
        let mut isolates: Vec<Isolate> = (0..count).map(|_| isolate(&engine)).collect();
        for each in &mut isolates {
            assert_eq!(start(each, "noop"), "");
        }
        let began = Instant::now();
        let calls: Vec<Call> = isolates.iter_mut().map(|each| call(each, "spin", iterations)).collect();
        let results: Vec<String> = calls.into_iter().map(wait).collect();
        elapsed = began.elapsed();
        // The same work gives the same answer everywhere.
        assert!(results.iter().all(|result| *result == results[0]), "{results:?}");
        for each in &mut isolates {
            stop(each);
        }
    }
    shutdown(engine);
    elapsed
}

#[test]
fn isolates_run_on_several_cores_at_once() {
    let _turn = alone();
    const COUNT: usize = 4;
    if cores() < COUNT {
        eprintln!("skipped: needs {COUNT} cores");
        return;
    }
    if SANITIZED {
        // Still races the workers; the timing means nothing.
        spin_together(COUNT as u32, COUNT, "20000");
        return;
    }
    let iterations = "1000000";
    let alone = spin_together(COUNT as u32, 1, iterations);
    let parallel = spin_together(COUNT as u32, COUNT, iterations);
    let serial = spin_together(1, COUNT, iterations);
    eprintln!("spin: alone {alone:?}, {COUNT} in parallel {parallel:?}, {COUNT} on one worker {serial:?}");
    // Four Isolates on four workers take about as long as one; on one worker,
    // about four times as long. The bounds leave room for a loaded machine.
    assert!(parallel < alone * 2, "parallel did not overlap");
    assert!(serial > parallel * 2, "one worker should serialize");
}

/// A counter Isolate exposing `counter`, and `clients` Isolates bound to it.
fn counter_and_senders(engine: &Engine, clients: usize) -> (Isolate, Vec<Isolate>) {
    let mut service = isolate(engine);
    service.expose("counter").unwrap();
    let mut senders: Vec<Isolate> = (0..clients).map(|_| isolate(engine)).collect();
    for sender in &mut senders {
        sender.bind("counter", &service, "counter").unwrap();
    }
    assert_eq!(start(&mut service, "start_counter"), "");
    for sender in &mut senders {
        assert_eq!(start(sender, "noop"), "");
    }
    (service, senders)
}

fn floods(senders: &mut [Isolate], messages: u32) -> Vec<Call> {
    senders
        .iter_mut()
        .enumerate()
        .map(|(i, sender)| call(sender, "flood", &format!("{}{messages}", (b'a' + i as u8) as char)))
        .collect()
}

/// Several clients on other workers flood one counter through a binding.
/// Mailboxes stay modest: freeing is linear in a domain's live blocks.
fn flood(workers: u32, clients: usize, messages: u32) -> String {
    let engine = engine_with(workers);
    let report;
    {
        let (mut service, mut senders) = counter_and_senders(&engine, clients);
        let calls = floods(&mut senders, messages);
        for call in calls {
            assert_eq!(wait(call), "sent");
        }
        report = wait(call(&mut service, "report", ""));
        for sender in &mut senders {
            stop(sender);
        }
        stop(&mut service);
    }
    shutdown(engine);
    report
}

#[test]
fn messages_through_a_binding_keep_their_order() {
    let _turn = alone();
    assert_eq!(flood(4, 4, 1000), "4000:in_order");
}

#[test]
fn one_worker_still_runs_everything() {
    let _turn = alone();
    assert_eq!(flood(1, 4, 1000), "4000:in_order");
}

#[test]
fn stopping_a_target_while_others_send_to_it() {
    let _turn = alone();
    let engine = engine_with(4);
    {
        let (mut service, mut senders) = counter_and_senders(&engine, 4);
        let calls = floods(&mut senders, 2_000_000);
        // Mid-flood: later sends see an unregistered name.
        stop(&mut service);
        for call in calls {
            assert_eq!(wait(call), "stopped");
        }
        for sender in &mut senders {
            stop(sender);
        }
    }
    shutdown(engine);
}

/// Host operations on a busy Isolate wait at most a slice for its lock.
#[test]
fn host_control_is_not_starved_by_a_busy_isolate() {
    let _turn = alone();
    let engine = engine_with(2);
    {
        let mut busy = isolate(&engine);
        assert_eq!(start(&mut busy, "noop"), "");
        let spinning = call(&mut busy, "spin", "50000000");
        let began = Instant::now();
        for _ in 0..100 {
            assert!(!busy.resource_usage().unwrap().closed);
        }
        assert!(began.elapsed() < Duration::from_secs(1), "{:?}", began.elapsed());
        stop(&mut busy); // cancels the spin
        drop(spinning);
    }
    shutdown(engine);
}

/// A host blocked in a wait is woken by the completion, not by a poll: a
/// no-op call settles in microseconds, so 200 of them take far less than the
/// 200 ms one poll a millisecond would cost.
#[test]
fn blocking_wait_wakes_on_completion() {
    let _turn = alone();
    if SANITIZED {
        return;
    }
    for workers in [1, 4] {
        let engine = engine_with(workers);
        {
            let mut one = isolate(&engine);
            assert_eq!(start(&mut one, "noop"), "");
            // A polling wait would cost its interval on every call: 200 ms
            // more at 1 ms. The budget is 50 ms, or on a machine where waking
            // a thread is slow (a shared CI host) eight times what 200
            // wakeup round trips cost there.
            let budget = Duration::from_millis(50).max(8 * wakeup_round_trips(200));
            let began = Instant::now();
            for _ in 0..200 {
                assert_eq!(wait(call(&mut one, "noop", "")), "");
            }
            let elapsed = began.elapsed();
            assert!(elapsed < budget, "{elapsed:?} with {workers} workers, budget {budget:?}");
            stop(&mut one);
        }
        shutdown(engine);
    }
}

/// A receive timeout fires at its deadline: workers sleep until the earliest
/// deadline instead of polling, and on Darwin the timekeeper's timer opts
/// out of coalescing, which otherwise adds milliseconds to a 20 ms sleep.
/// The budget is 1 ms past what this machine's own precise timer takes; a
/// machine whose timer is itself half a millisecond late, like a shared CI
/// virtual machine, can't time it, and the test says so instead.
#[test]
fn timers_fire_on_time() {
    let _turn = alone();
    if SANITIZED {
        return;
    }
    let host = host_timer_lateness().as_micros();
    eprintln!("this machine's precise timer is {host} us late at the median");
    if host > 500 {
        eprintln!("skipped: libbeam's timers can't be told apart from this machine's");
        return;
    }
    for workers in [1, 4] {
        let engine = engine_with(workers);
        {
            let mut one = isolate(&engine);
            assert_eq!(start(&mut one, "noop"), "");
            let mut late: Vec<i64> = (0..10)
                .map(|_| {
                    let slept: i64 = wait(call(&mut one, "nap", "20")).parse().unwrap();
                    assert!(slept >= 20_000, "slept {slept} us");
                    slept - 20_000
                })
                .collect();
            late.sort_unstable();
            let budget = 1000 + host as i64;
            assert!(late[5] < budget, "median lateness {} us with {workers} workers, budget {budget} us", late[5]);
            stop(&mut one);
        }
        shutdown(engine);
    }
}

#[test]
fn timekeeper_handoff_while_other_worker_is_busy() {
    let _turn = alone();
    let engine = engine_with(2);
    {
        let mut sleeper = isolate(&engine);
        let mut spinner = isolate(&engine);
        assert_eq!(start(&mut sleeper, "noop"), "");
        assert_eq!(start(&mut spinner, "noop"), "");

        for round in 0..10 {
            let mut nap = call(&mut sleeper, "nap", "15");
            // Let both workers settle and park (one as timekeeper, one idle).
            std::thread::sleep(Duration::from_millis(3));
            // Keep one worker continuously busy on a long Erlang loop; the
            // other worker must take over timekeeper duty and fire the 15 ms
            // timer on time rather than sleeping forever.
            let mut spin = call(&mut spinner, "spin", "50000000");
            let answer = nap.wait(Duration::from_millis(500));
            let _ = spin.cancel();
            let _ = spin.wait(Duration::from_secs(2));
            assert!(
                matches!(answer, Some(Ok(_))),
                "round {round}: 15 ms timer did not fire within 500 ms while another isolate was spinning: {answer:?}"
            );
        }

        stop(&mut sleeper);
        stop(&mut spinner);
    }
    shutdown(engine);
}

#[test]
fn worker_count_is_checked() {
    let _turn = alone();
    assert!(Engine::new(EngineOptions { worker_threads: 257, ..EngineOptions::default() }).is_err());
}
