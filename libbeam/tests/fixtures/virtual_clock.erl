% SPDX-License-Identifier: Apache-2.0
-module(virtual_clock).
-export([entry/1, advanced/1, due_timeout/1, auto_timeout/1]).
entry(_) ->
    946684800000 = erlang:system_time(millisecond),
    0 = erlang:monotonic_time(millisecond),
    <<"ok">>.
advanced(_) ->
    946684801500 = erlang:system_time(millisecond),
    1500 = erlang:monotonic_time(millisecond),
    <<"ok">>.
due_timeout(_) ->
    receive after 0 -> <<"ok">> end.
auto_timeout(_) ->
    Start = erlang:monotonic_time(millisecond),
    receive after 250 ->
        case erlang:monotonic_time(millisecond) - Start of
            250 -> <<"ok">>;
            _ -> <<"bad">>
        end
    end.
