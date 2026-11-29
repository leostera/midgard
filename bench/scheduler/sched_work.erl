-module(sched_work).
-export([noop/1, spin/1, start_ticker/1, ticks/1, start_pong/1, ping/1]).

%% The smallest call: measures admission, scheduling and completion.
noop(_) -> <<>>.

%% CPU-bound, allocation-free work: N iterations of a small recurrence.
spin(Input) -> spin(binary_to_integer(Input), 0).
spin(0, Acc) -> integer_to_binary(Acc);
spin(N, Acc) -> spin(N - 1, (Acc * 31 + N) rem 1000003).

%% A process that wakes every Period ms and records how late each wakeup was.
start_ticker(Input) ->
    Period = binary_to_integer(Input),
    register(ticker, spawn(fun() -> tick(Period, 0, 0, 0) end)),
    <<>>.

tick(Period, Count, Late, Max) ->
    Before = erlang:monotonic_time(microsecond),
    receive
        {ticks, From} ->
            %% Max restarts at each read, so it covers one measured window.
            From ! {ticks, Count, Late, Max},
            tick(Period, Count, Late, 0)
    after Period ->
        Lateness = erlang:monotonic_time(microsecond) - Before - Period * 1000,
        tick(Period, Count + 1, Late + Lateness, max(Max, Lateness))
    end.

%% Returns <<Count:64, LateMicros:64, MaxLateMicros:64, NowMicros:64>>, the
%% last read on the Isolate's own monotonic clock, so each Isolate's window is
%% exact however long the host takes to read them all.
ticks(_) ->
    ticker ! {ticks, self()},
    receive
        {ticks, Count, Late, Max} ->
            Now = erlang:monotonic_time(microsecond),
            <<Count:64, Late:64/signed, Max:64/signed, Now:64/signed>>
    after 5000 -> <<>>
    end.

%% The other side of a ping pair: answers through the binding `ping_inbox`.
start_pong(_) ->
    register(pong, spawn(fun pong/0)),
    <<>>.

pong() ->
    receive
        {ping, N} -> ping_inbox ! {pong, N}, pong()
    end.

%% Runs Rounds round trips to the bound name `pong` and back.
ping(Input) ->
    Rounds = binary_to_integer(Input),
    case whereis(ping_inbox) of
        undefined -> register(ping_inbox, self());
        _ -> ok
    end,
    ping_loop(1, Rounds).

ping_loop(N, Rounds) when N > Rounds -> <<"ok">>;
ping_loop(N, Rounds) ->
    pong ! {ping, N},
    receive
        {pong, N} -> ping_loop(N + 1, Rounds)
    after 5000 -> <<"timeout">>
    end.

