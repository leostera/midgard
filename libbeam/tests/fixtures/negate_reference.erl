%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
-module(negate_reference).
-export([run/0]).
run() ->
    lists:foreach(fun({N,Expected}) ->
        Expected = negate_slice:negate(N), N = negate_slice:positive(N),
        N = negate_slice:positive_dynamic('+',N), N = positive_guard_slice:positive(N), N = negate_slice:positive_guarded(N), N = negate_slice:positive_kept(N)
    end,
        [{-(1 bsl 59),1 bsl 59},{1 bsl 59,-(1 bsl 59)},
         {(1 bsl 59)-1,1-(1 bsl 59)},{-42,42},{0,0},{42,-42},
         {340282366920938463426481119284349108225,-340282366920938463426481119284349108225},
         {-340282366920938463426481119284349108225,340282366920938463426481119284349108225}]),
    lists:foreach(fun(Bits) ->
        <<Value:64/float>> = <<Bits:64>>,
        <<Actual:64>> = <<(negate_slice:negate(Value)):64/float>>,
        Expected = Bits bxor 16#8000000000000000,
        Expected = Actual,
        ok = compiled_plus(Bits, negate_slice:positive(Value)),
        <<Bits:64>> = <<(negate_slice:positive_dynamic('+',Value)):64/float>>,
        ok = compiled_plus(Bits, positive_guard_slice:positive(Value)),
        ok = compiled_plus(Bits, negate_slice:positive_guarded(Value)),
        <<Bits:64>> = <<(negate_slice:positive_kept(Value)):64/float>>
    end, [0,16#8000000000000000,16#3ff8000000000000,16#bff8000000000000,
          1,16#8000000000000001,16#7fefffffffffffff,16#ffefffffffffffff]),
    yes = negate_slice:guarded(-42),
    lists:foreach(fun(Value) ->
        no = negate_slice:guarded(Value),
        try negate_slice:negate(Value) of _ -> error(expected_badarith)
        catch error:badarith -> ok end
    end, [true,[]]),
    lists:foreach(fun(Value) ->
        no = positive_guard_slice:positive(Value), no = negate_slice:positive_guarded(Value),
        try negate_slice:positive(Value) of _ -> error(expected_badarith)
        catch error:badarith -> ok end,
        try negate_slice:positive_dynamic('+',Value) of _ -> error(expected_badarith)
        catch error:badarith -> ok end
    end,[true,[],{1},[1],<<"1">>]),
    42 = negate_slice:kept(-42),
    Payload = binary:copy(<<0,1,255>>, 10000),
    Payload = negate_slice:copy(Payload),
    Payload = negate_slice:positive_copy(Payload),
    io:format("OTP_NEGATE_REFERENCE_OK integers=true float_bits=true signed_zero=true badarith=true guard=true~n").

%% Unary + returns its operand, -0.0 included, as erlang:'+'/1 does. OTP's
%% x86-64 JIT compiles it as Src + 0 (erts/emulator/beam/jit/x86/ops.tab,
%% `gc_bif1 ... splus/1 => gen_plus ... Src i`), which turns -0.0 into +0.0,
%% and a guard on it then fails. The interpreter and the arm64 JIT keep the
%% sign, and so does libbeam; only that installed deviation is accepted.
compiled_plus(Bits, Result) when is_float(Result) ->
    case <<Result:64/float>> of
        <<Bits:64>> -> ok;
        <<0:64>> when Bits =:= 16#8000000000000000 -> x86_jit_plus();
        Other -> {mismatch, Bits, Other}
    end;
compiled_plus(16#8000000000000000, no) -> x86_jit_plus();
compiled_plus(Bits, Other) -> {mismatch, Bits, Other}.

x86_jit_plus() ->
    case {erlang:system_info(emu_flavor), erlang:system_info(system_architecture)} of
        {jit, "x86_64" ++ _} -> ok;
        Installed -> {unexpected_signed_zero_loss, Installed}
    end.
