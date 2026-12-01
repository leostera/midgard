%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
%% Calls native_stub's host functions and says what came back.
-module(native_caller).
-export([echo/1, raise/1, silent/1, refused/1, fresh/1, unbound/1, together/1]).

echo(_) ->
    Term = {answer, 42, <<"x">>, [1.5, -7, 1 bsl 70], #{k => v}},
    [Term] = native_stub:echo(Term),
    <<"echoed">>.
raise(_) ->
    try native_stub:fail() catch error:boom:Trace -> raised(Trace) end.
%% The host function is the top frame, as a NIF is on the BEAM.
raised([{native_stub, fail, 0, []} | _]) -> <<"raised">>.
silent(_) ->
    try native_stub:silent() catch error:{native_error, silent, 0} -> <<"native_error">> end.
refused(_) ->
    try native_stub:echo([self()]) catch error:badarg -> <<"badarg">> end.
fresh(_) ->
    true = is_atom(native_stub:fresh()),
    <<"fresh">>.
unbound(_) ->
    native_stub:unbound(1).
%% Native calls from several processes at once, each answered.
together(_) ->
    Parent = self(),
    Pids = spawn_echoes(Parent, 8),
    collect(Pids),
    <<"together">>.

spawn_echoes(_, 0) -> [];
spawn_echoes(Parent, N) ->
    Pid = spawn(fun() -> Parent ! {self(), native_stub:echo(N)} end),
    [{Pid, N} | spawn_echoes(Parent, N - 1)].

collect([]) -> ok;
collect([{Pid, N} | Rest]) ->
    receive {Pid, [N]} -> collect(Rest) end.
