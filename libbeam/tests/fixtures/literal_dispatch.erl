%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
-module(literal_dispatch).
-export([map/1, tuple/1, list/1]).
%% Consolidated protocols (Elixir 1.21) keep their implementations as funs
%% inside a literal map and call the one they look up; the funs are never
%% made at run time. The first byte of the payload picks the fun.
map(<<Key, _/binary>> = Payload) ->
    #{Key := Fun} = #{$e => fun literal_dispatch_impl:echo/1, $r => fun literal_dispatch_impl:reverse/1},
    Fun(Payload).
tuple(<<Index, _/binary>> = Payload) ->
    Fun = element(Index - $0, {fun literal_dispatch_impl:echo/1, fun literal_dispatch_impl:reverse/1}),
    Fun(Payload).
list(<<Index, _/binary>> = Payload) ->
    Fun = nth(Index - $0, [fun literal_dispatch_impl:echo/1, fun literal_dispatch_impl:reverse/1]),
    Fun(Payload).
nth(1, [Fun | _]) -> Fun;
nth(N, [_ | Rest]) -> nth(N - 1, Rest).
