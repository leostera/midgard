// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! libbeam's public API, through the Rust bindings to its C API: Isolates
//! running real fixtures, their failures, their clocks and their reclamation.

use libbeam::{ErrorCode, IsolateOptions, VirtualTime};
use libbeam_tests::engine::{engine, error, isolate, load, ok, reclaim, shutdown};
use libbeam_tests::{beam, etf, source};

macro_rules! process_contracts {
    ($($name:ident: $function:literal;)*) => {
        $( #[test] fn $name() { process_contract($function); } )*
    };
}

/// A process-effect contract (timers, aliases, monitors, links, names,
/// selective receive) runs to `ok` exactly once, while a peer running the
/// same module answers, and leaves both Isolates usable and reclaimable.
fn process_contract(function: &str) {
    let mut code = beam("process_contracts");
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        let mut peer = libbeam_tests::engine::isolate(&engine);
        load(&mut isolate, &[&code]);
        load(&mut peer, &[&code]);
        // Loading copies: the caller's bytes are no longer needed.
        code.fill(0xa5);
        let input = [0, 1, 255, 127, 0, 42];
        let mut pending = isolate.start("process_contracts", function, &input).unwrap();
        let mut other = peer.start("process_contracts", "identity", &input).unwrap();
        assert_eq!(ok(&mut other), input);
        assert_eq!(ok(&mut pending), b"ok", "{function}");
        // A settled call keeps its outcome.
        assert_eq!(ok(&mut pending), b"ok");
        let mut reused = isolate.call("process_contracts", "identity", &input).unwrap();
        assert_eq!(ok(&mut reused), input);
        drop((pending, other, reused));
        reclaim(&mut isolate);
        let mut survived = peer.call("process_contracts", "identity", &input).unwrap();
        assert_eq!(ok(&mut survived), input);
        drop(survived);
        reclaim(&mut peer);
    }
    shutdown(engine);
}

process_contracts! {
    process_absolute_timer_test: "absolute_timer";
    process_alias_explicit_test: "alias_explicit";
    process_alias_reply_test: "alias_reply";
    process_demonitor_flush_test: "demonitor_flush";
    process_monitor_tag_test: "monitor_tag";
    process_name_registry_test: "names";
    process_selective_fifo_test: "selective_fifo";
    process_timer_cancel_race_test: "timer_cancel_race";
    process_timer_cancel_test: "timer_cancel";
    process_timer_delivery_test: "timer_delivery";
    process_trapped_link_test: "trapped_link";
    process_unlink_before_exit_test: "unlink_before_exit";
}

/// Code whose program counter leaves the module fails its own call; it
/// can't abort the worker another Isolate runs on.
#[test]
fn beam_image_runtime_refusal_test() {
    let malformed = std::fs::read(source("libbeam/tests/fuzz_corpus/beam_image/runtime_invalid_pc.beam")).unwrap();
    let clean = beam("probe_b/probe");
    let engine = engine();
    {
        let mut bad = isolate(&engine);
        let mut good = libbeam_tests::engine::isolate(&engine);
        load(&mut bad, &[&malformed]);
        load(&mut good, &[&clean]);
        let mut bad_call = bad.start("probe", "boot", &[]).unwrap();
        let mut good_call = good.start("probe", "boot", &[]).unwrap();
        let failure = error(&mut bad_call);
        assert!(
            matches!(failure.code, ErrorCode::Unsupported | ErrorCode::Exception),
            "unexpected malformed-code result: {failure}"
        );
        assert_eq!(ok(&mut good_call), b"B:ready");
        drop((bad_call, good_call));
        reclaim(&mut bad);
        reclaim(&mut good);
    }
    shutdown(engine);
}

/// UTF-8, float, Unicode, counter and GC paths of the binary runtime run to
/// `ok`; with a work limit of one unit the same call stops at the limit.
#[test]
fn binary_runtime_paths_execution() {
    let module = beam("binary_runtime_paths");
    let shim = beam("os");
    let input = etf::contract_request("runtime_paths", "direct");
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        load(&mut isolate, &[&shim, &module]);
        let mut call = isolate.start("binary_runtime_paths", "entry", &input).unwrap();
        assert_eq!(ok(&mut call), b"ok");
        let mut identity = isolate.call("binary_runtime_paths", "identity", &input).unwrap();
        assert_eq!(ok(&mut identity), input);
        drop((call, identity));
        reclaim(&mut isolate);
    }
    {
        let options = IsolateOptions { invocation_work_limit: Some(1), ..IsolateOptions::default() };
        let mut limited = engine.create_isolate(&options).unwrap();
        load(&mut limited, &[&shim, &module]);
        match limited.start("binary_runtime_paths", "entry", &input) {
            Err(failure) => assert_eq!(failure.code, ErrorCode::WorkLimit),
            Ok(mut call) => assert_eq!(error(&mut call).code, ErrorCode::WorkLimit),
        }
        let mut reclamation = limited.stop().unwrap();
        assert!(matches!(reclamation.wait(libbeam_tests::engine::DEADLINE), Some(Ok(()))));
    }
    shutdown(engine);
}

/// An uncaught `undef` from guest code is the call's exception.
#[test]
fn error_action_code_test() {
    let code = beam("call_error_handler_opcode");
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        load(&mut isolate, &[&code]);
        let mut call = isolate.start("call_error_handler_opcode", "uncaught", &[131, 97, 7]).unwrap();
        let failure = error(&mut call);
        assert_eq!(failure.code, ErrorCode::Exception);
        assert_eq!(failure.message, "guest exception");
        drop(call);
        reclaim(&mut isolate);
    }
    shutdown(engine);
}

/// A module without the fun table its code refers to is refused at load,
/// and the Isolate still takes the intact module.
#[test]
fn lambda_error_opcode_test() {
    let valid = beam("lambda_error_opcode");
    let malformed = without_chunk(&valid, b"FunT").expect("the fixture has a FunT chunk");
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        let refused = isolate.load_modules(&[&malformed], libbeam::OnLoad::Reject).unwrap_err();
        assert!(!refused.message.is_empty());
        load(&mut isolate, &[&valid]);
        let mut reclamation = isolate.stop().unwrap();
        assert!(matches!(reclamation.wait(libbeam_tests::engine::DEADLINE), Some(Ok(()))));
    }
    shutdown(engine);
}

/// The BEAM file without the chunk `id`, with the container length fixed.
fn without_chunk(beam: &[u8], id: &[u8; 4]) -> Option<Vec<u8>> {
    let word = |offset: usize| u32::from_be_bytes(beam[offset..offset + 4].try_into().unwrap()) as usize;
    if beam.len() < 12 || &beam[..4] != b"FOR1" || &beam[8..12] != b"BEAM" {
        return None;
    }
    let mut offset = 12;
    while offset + 8 <= beam.len() {
        let padded = word(offset + 4).next_multiple_of(4);
        if padded > beam.len() - offset - 8 {
            return None;
        }
        if &beam[offset..offset + 4] == id {
            let mut out = beam[..offset].to_vec();
            out.extend_from_slice(&beam[offset + 8 + padded..]);
            let length = u32::try_from(out.len() - 8).ok()?;
            out[4..8].copy_from_slice(&length.to_be_bytes());
            return Some(out);
        }
        offset += 8 + padded;
    }
    None
}

/// The loader's fused register-window moves keep every operand in place:
/// `run/1` reverses 2 to 5 arguments through Y registers, and the bytes are
/// what OTP returns for the same module.
#[test]
fn move_windows_test() {
    let code = beam("move_windows");
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        load(&mut isolate, &[&code]);
        let mut call = isolate.start("move_windows", "run", &[]).unwrap();
        assert_eq!(ok(&mut call), [2, 1, 3, 2, 1, 4, 3, 2, 1, 5, 4, 3, 2, 1]);
        drop(call);
        reclaim(&mut isolate);
    }
    shutdown(engine);
}

const Y2K: u64 = 946_684_800_000;
const NIL: [u8; 2] = [131, 106];

fn virtual_isolate(engine: &libbeam::Engine, auto_advance: bool) -> libbeam::Isolate {
    let options = IsolateOptions {
        virtual_time: Some(VirtualTime { epoch_milliseconds: Y2K, auto_advance }),
        ..IsolateOptions::default()
    };
    let mut isolate = engine.create_isolate(&options).unwrap();
    load(&mut isolate, &[&beam("virtual_clock")]);
    isolate
}

fn clock_call(isolate: &mut libbeam::Isolate, function: &str, start: bool) -> Vec<u8> {
    let mut call = if start {
        isolate.start("virtual_clock", function, &NIL)
    } else {
        isolate.call("virtual_clock", function, &NIL)
    }
    .unwrap();
    ok(&mut call)
}

/// Clock reads and manual advancement are repeatable.
#[test]
fn virtual_time_reads_and_advances_repeatably() {
    let engine = engine();
    {
        let mut isolate = virtual_isolate(&engine, false);
        assert_eq!(clock_call(&mut isolate, "entry", true), b"ok");
        isolate.advance_time(1500).unwrap();
        assert_eq!(clock_call(&mut isolate, "advanced", false), b"ok");
        assert_eq!(clock_call(&mut isolate, "due_timeout", false), b"ok");
        reclaim(&mut isolate);
    }
    shutdown(engine);
}

/// With auto-advance, a receive timeout resolves at its virtual deadline.
#[test]
fn virtual_time_auto_advance_resolves_timeouts() {
    let engine = engine();
    {
        let mut isolate = virtual_isolate(&engine, true);
        assert_eq!(clock_call(&mut isolate, "auto_timeout", true), b"ok");
        reclaim(&mut isolate);
    }
    shutdown(engine);
}

/// Advancing needs a virtual clock and a representable delta.
#[test]
fn virtual_time_advance_requires_opt_in_and_range() {
    let engine = engine();
    {
        let mut real = isolate(&engine);
        assert_eq!(real.advance_time(1).unwrap_err().code, ErrorCode::InvalidState);
        let mut virtual_clock = virtual_isolate(&engine, false);
        assert_eq!(virtual_clock.advance_time(u64::MAX).unwrap_err().code, ErrorCode::InvalidArgument);
        reclaim(&mut real);
        reclaim(&mut virtual_clock);
    }
    shutdown(engine);
}
