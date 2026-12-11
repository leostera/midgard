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

fn compile_erlang(module: &str, source_code: &str) -> Vec<u8> {
    let dir = tempfile::tempdir().unwrap();
    let erl_path = dir.path().join(format!("{module}.erl"));
    std::fs::write(&erl_path, source_code).unwrap();
    let output = std::process::Command::new("erlc")
        .arg("+deterministic")
        .arg("-o")
        .arg(dir.path())
        .arg(&erl_path)
        .output()
        .expect("erlc (OTP 29) must be on PATH");
    assert!(
        output.status.success(),
        "erlc failed for {module}:\nstdout: {}\nstderr: {}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );
    std::fs::read(dir.path().join(format!("{module}.beam"))).unwrap()
}

fn run_inline_erlang(module: &str, source_code: &str) {
    let code = compile_erlang(module, source_code);
    let engine = engine();
    {
        let mut isolate = isolate(&engine);
        load(&mut isolate, &[&code]);
        let mut call = isolate.start(module, "entry", &[]).unwrap();
        assert_eq!(ok(&mut call), b"ok", "{module} failed");
        drop(call);
        reclaim(&mut isolate);
    }
    shutdown(engine);
}

/// OTP-29 `-record` updates emit `i_update_record_copy_*` / `i_update_record_in_place_*`
/// with packed operands in `I[1]` and the new element in `I[2]`.
#[test]
fn otp29_record_update_packed_operands_test() {
    run_inline_erlang(
        "reg_record_update",
        r#"-module(reg_record_update).
-export([entry/1]).
-record(st, {a = 1, b = 2, c = 3, d = 4}).

entry(_) ->
    S0 = id(#st{a = 10, b = 20, c = 30, d = 40}),
    S1 = update_multi(S0, 99),
    #st{a = 10, b = 99, c = 99, d = done} = S1,
    S2 = update_from_y(S1, <<"val">>),
    #st{a = <<"val">>, b = 99, c = 99, d = done} = S2,
    %% Original record must remain unmodified.
    #st{a = 10, b = 20, c = 30, d = 40} = S0,
    <<"ok">>.

update_multi(St = #st{}, Val) ->
    St1 = St#st{b = Val},
    St1#st{c = Val, d = done}.

update_from_y(St = #st{}, Val) ->
    Tag = id(Val),
    St#st{a = Tag}.

id(X) -> X.
"#,
    );
}

/// `is_eq_fSs` / `is_ne_fSs` plus sibling packed bitstring opcodes
/// (`i_bs_get_utf8_*`, `i_bs_get_fixed_integer_*`) unpack operands in the
/// exact word order emitted by `beam_emit.c`.
#[test]
fn loose_equality_and_packed_bs_opcodes_test() {
    run_inline_erlang(
        "reg_packed_opcodes",
        r#"-module(reg_packed_opcodes).
-export([entry/1]).

entry(_) ->
    %% is_eq_fSs / is_ne_fSs in x and y registers, taken and not-taken branches.
    eq = loose_eq(id(1), id(1.0)),
    ne = loose_eq(id(1), id(2)),
    eq = loose_eq(id(<<"abc">>), id(<<"abc">>)),
    ne = loose_eq(id(ready), id(stopped)),
    ok = distinct_three(id(ready), id(running), id(done)),
    fail = distinct_three(id(ready), id(ready), id(done)),
    fail = distinct_three(id(ready), id(1), id(1.0)),
    diff = compare_y(id(online), id(offline)),
    same = compare_y(id(42), id(42.0)),
    %% i_bs_get_utf8_{x,y}fd (ASCII, multi-byte, and invalid UTF-8 fail-jump).
    {ok, $A, <<"bc">>} = match_utf8(id(<<"Abc">>)),
    {ok, 16#2603, <<"!">>} = match_utf8(id(<<16#E2, 16#98, 16#83, $!>>)),
    bad = match_utf8(id(<<16#FF, 16#FE>>)),
    {ok, $Z, <<>>} = match_utf8_y(id(<<"Z">>)),
    bad = match_utf8_y(id(<<16#80>>)),
    %% i_bs_get_fixed_integer_{x,y}Itd (little-endian signed 16-bit + 8-bit).
    {-2, 7, <<"tail">>} = match_fixed_int(id(<<-2:16/little-signed, 7:8, "tail">>)),
    bad = match_fixed_int(id(<<1, 2>>)),
    {-300, 255} = match_fixed_int_y(id(<<-300:16/little-signed, 255:8>>)),
    <<"ok">>.

loose_eq(A, B) when A == B -> eq;
loose_eq(_, _) -> ne.

distinct_three(A, B, C) when A /= B, B /= C -> ok;
distinct_three(_, _, _) -> fail.

compare_y(A, B) ->
    X = id(A),
    Y = id(B),
    case X /= Y of
        true -> diff;
        false -> same
    end.

match_utf8(<<C/utf8, Rest/binary>>) -> {ok, C, Rest};
match_utf8(_) -> bad.

match_utf8_y(Bin) ->
    Tag = id(ok),
    case Bin of
        <<C/utf8, Rest/binary>> -> {Tag, C, Rest};
        _ -> bad
    end.

match_fixed_int(<<A:16/little-signed, B:8, Rest/binary>>) -> {A, B, Rest};
match_fixed_int(_) -> bad.

match_fixed_int_y(Bin) ->
    _ = id(Bin),
    case Bin of
        <<A:16/little-signed, B:8>> -> {A, B};
        _ -> bad
    end.

id(X) -> X.
"#,
    );
}

/// Process dictionary supports general Erlang term keys (tuples like
/// `{credit_from, Pid}`, binaries, pids, refs, lists, floats vs ints)
/// with exact structural equality (`=:=`) across garbage collection.
#[test]
fn process_dictionary_general_keys_test() {
    run_inline_erlang(
        "reg_proc_dict_keys",
        r#"-module(reg_proc_dict_keys).
-export([entry/1]).

entry(_) ->
    Self = self(),
    Ref = make_ref(),
    KeyTuple = id({credit_from, Self}),
    undefined = put(KeyTuple, 400),
    %% Reconstruct a structurally equal tuple key after GC.
    true = erlang:garbage_collect(),
    400 = get(id({credit_from, Self})),
    400 = put(id({credit_from, Self}), 399),
    399 = get(id({credit_from, Self})),

    %% Binary (heap and sub-binary), pid, ref, and list keys.
    Full = id(<<"prefix:key">>),
    <<_:7/binary, SubKey/binary>> = Full,
    undefined = put(<<"key">>, bin_val),
    bin_val = get(SubKey),
    undefined = put(Self, pid_val),
    pid_val = get(Self),
    undefined = put(Ref, ref_val),
    ref_val = get(Ref),
    undefined = put([a, b], list_val),
    list_val = get(id([a, b])),

    %% Exact equality: 1 and 1.0 are distinct keys.
    undefined = put(1, int_one),
    undefined = put(1.0, float_one),
    int_one = get(1),
    float_one = get(1.0),

    %% get_keys/1 and erase/1 with composite keys.
    [{credit_from, Self}] = get_keys(399),
    399 = erase(id({credit_from, Self})),
    undefined = get(id({credit_from, Self})),
    bin_val = erase(SubKey),
    undefined = get(<<"key">>),
    pid_val = erase(Self),
    ref_val = erase(Ref),
    list_val = erase(id([a, b])),
    int_one = erase(1),
    float_one = erase(1.0),
    [] = get(),
    <<"ok">>.

id(X) -> X.
"#,
    );
}

/// Relational comparisons (`<`, `=<`, `>`, `>=`, `min/2`, `max/2`, and guards)
/// implement Erlang lexicographical ordering on binaries/bitstrings and Erlang
/// term ordering for mixed types.
#[test]
fn binary_relational_comparison_test() {
    run_inline_erlang(
        "reg_binary_cmp",
        r#"-module(reg_binary_cmp).
-export([entry/1]).

entry(_) ->
    A = id(<<"a">>),
    B = id(<<"b">>),
    AB = id(<<"ab">>),
    Empty = id(<<>>),
    Zero = id(<<0>>),
    High = id(<<255>>),
    Mid = id(<<127>>),

    true = A < B,
    true = A =< B,
    true = A =< id(<<"a">>),
    false = B < A,
    false = B =< A,
    true = B > A,
    true = B >= A,
    true = A >= id(<<"a">>),
    true = Empty < Zero,
    true = A < AB,
    true = AB > A,
    true = High > Mid,
    false = High < Mid,

    %% Guards (`is_lt` / `is_ge` opcodes).
    lt = cmp_guard(A, B),
    eq = cmp_guard(A, id(<<"a">>)),
    gt = cmp_guard(B, A),

    %% min/2 and max/2 on binaries.
    <<"a">> = min(A, B),
    <<"b">> = max(A, B),
    <<"a">> = min(A, AB),
    <<"ab">> = max(A, AB),

    %% Sub-binaries and unaligned bitstrings.
    <<_:8, SubA:1/binary, SubB:1/binary>> = id(<<"xab">>),
    true = SubA < SubB,
    true = SubA =< A,
    true = SubA >= A,
    <<_:3, UnA:5/bitstring, UnB:5/bitstring, _:3>> = id(<<2#00001010, 2#11100000>>),
    %% UnA = <<2#01010:5>>, UnB = <<2#11100:5>>
    true = UnA < UnB,
    true = id(<<0:1>>) < id(<<1:1>>),
    true = id(<<1:1>>) > id(<<1:2>>),
    true = id(<<0:1>>) < id(<<0:2>>),

    %% Mixed-type Erlang term ordering (bitstrings are highest rank).
    true = id(1) < Empty,
    true = id(atom) < Empty,
    true = id({a, b}) < Empty,
    true = id(#{a => 1}) < Empty,
    true = id([]) < Empty,
    true = id([1, 2]) < Empty,
    true = A > id([999]),
    <<"ok">>.

cmp_guard(X, Y) when X < Y -> lt;
cmp_guard(X, Y) when X > Y -> gt;
cmp_guard(_, _) -> eq.

id(X) -> X.
"#,
    );
}

/// `erlang:external_size/1` measures binaries and bitstrings without writing
/// through a NULL buffer pointer (`writer->measure_only`).
#[test]
fn external_size_binary_and_bitstring_test() {
    run_inline_erlang(
        "reg_external_size",
        r#"-module(reg_external_size).
-export([entry/1]).

entry(_) ->
    ok = check_ext(<<>>),
    ok = check_ext(<<"a">>),
    ok = check_ext(<<"hello world">>),
    ok = check_ext(<<1:3>>),
    ok = check_ext(<<2#10101010, 2#110:3>>),
    ok = check_ext({<<"bin">>, [<<1, 2, 3>>, <<5:5>>], #{k => <<"v">>}}),
    %% Unaligned sub-binary and unaligned bitstring.
    <<_:3, SubBin:3/binary, _:5>> = id(<<2#101:3, "xyz", 2#01011:5>>),
    ok = check_ext(SubBin),
    <<_:5, SubBits:11/bitstring>> = id(<<16#AA, 16#55>>),
    ok = check_ext(SubBits),
    <<"ok">>.

check_ext(Term) ->
    T = id(Term),
    Expected = byte_size(erlang:term_to_binary(T)),
    Expected = erlang:external_size(T),
    ok.

id(X) -> X.
"#,
    );
}

/// Regression tests for `erlang:binary_part/3` negative-length semantics,
/// `erlang:list_to_binary/1` list-only check, `binary:match/2` longest-match
/// tie-breaking, unaligned sub-binaries in `binary:match/2`, `binary:split/2`,
/// `erlang:decode_packet/3`, `erlang:md5_update/2`, and `erts_internal:map_next/3` path.
#[test]
fn binary_bifs_semantics_and_unaligned_subbinaries_test() {
    run_inline_erlang(
        "reg_binary_bifs",
        r#"-module(reg_binary_bifs).
-export([entry/1]).

entry(_) ->
    ok = step(<<"binary_part">>, fun() ->
        Bin = id(<<"hello">>),
        <<"he">> = erlang:binary_part(Bin, 0, 2),
        <<"lo">> = erlang:binary_part(Bin, 5, -2),
        <<"ell">> = erlang:binary_part(Bin, 4, -3),
        <<>> = erlang:binary_part(Bin, 5, 0),
        <<>> = erlang:binary_part(Bin, 0, 0),
        badarg = catch_badarg(fun() -> erlang:binary_part(Bin, -1, 1) end),
        badarg = catch_badarg(fun() -> erlang:binary_part(Bin, 1, -2) end),
        badarg = catch_badarg(fun() -> erlang:binary_part(Bin, 6, -1) end),
        badarg = catch_badarg(fun() -> erlang:binary_part(Bin, 4, 2) end),
        ok
    end),
    ok = step(<<"list_to_binary">>, fun() ->
        <<"hi">> = erlang:list_to_binary(id([$h, <<"i">>])),
        <<>> = erlang:list_to_binary(id([])),
        badarg = catch_badarg(fun() -> erlang:list_to_binary(id(<<"hi">>)) end),
        ok
    end),
    ok = step(<<"binary_match">>, fun() ->
        {0, 2} = binary:match(id(<<"\r\n">>), id([<<"\r">>, <<"\r\n">>])),
        {0, 2} = binary:match(id(<<"abc">>), id([<<"a">>, <<"ab">>])),
        {1, 2} = binary:match(id(<<"xab">>), id([<<"ab">>, <<"b">>])),
        ok
    end),
    ok = step(<<"unaligned_search">>, fun() ->
        Raw = id(<<2#101:3, "foo=bar", 2#01011:5>>),
        <<_:3, Unaligned:7/binary, _:5>> = Raw,
        {3, 1} = binary:match(Unaligned, id(<<"=">>)),
        <<_:5, UnalignedPat:1/binary, _:3>> = id(<<2#11111:5, "=", 2#000:3>>),
        {3, 1} = binary:match(Unaligned, UnalignedPat),
        [<<"foo">>, <<"bar">>] = binary:split(Unaligned, UnalignedPat),
        ok
    end),
    ok = step(<<"decode_packet">>, fun() ->
        PktRaw = id(<<2#110:3, 0, 3, "abc", "Z", 2#01010:5>>),
        <<_:3, UnalignedPkt:6/binary, _:5>> = PktRaw,
        {ok, <<"abc">>, <<"Z">>} = erlang:decode_packet(2, UnalignedPkt, []),
        ok
    end),
    ok = step(<<"md5">>, fun() ->
        Md5State0 = erlang:md5_init(),
        Md5Len = byte_size(Md5State0),
        <<_:3, UnalignedState:Md5Len/binary, _:5>> = id(<<2#101:3, Md5State0/binary, 2#01010:5>>),
        Md5State1 = erlang:md5_update(UnalignedState, <<"midgard">>),
        Digest = erlang:md5_final(Md5State1),
        Digest = erlang:md5(<<"midgard">>),
        ok
    end),
    ok = step(<<"map_next">>, fun() ->
        M = id(#{a => 1, b => 2, c => 3}),
        All = erts_internal:map_next(0, M, []),
        3 = length(All),
        Rest1 = erts_internal:map_next(1, M, []),
        2 = length(Rest1),
        Rest3 = erts_internal:map_next(3, M, []),
        [] = Rest3,
        ok
    end),
    <<"ok">>.

step(Name, Fun) ->
    try Fun() of
        ok -> ok
    catch
        C:R -> erlang:exit({failed_step, Name, C, R})
    end.

catch_badarg(Fun) ->
    try Fun() of
        V -> {unexpected, V}
    catch
        error:badarg -> badarg
    end.

id(X) -> X.
"#,
    );
}
