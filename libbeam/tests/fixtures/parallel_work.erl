-module(parallel_work).
-export([noop/1, nap/1, spin/1, start_counter/1, report/1, flood/1]).

noop(_) -> <<>>.

%% Sleeps N ms in a timed receive; returns the elapsed microseconds.
nap(Input) ->
    Before = erlang:monotonic_time(microsecond),
    receive never -> ok after binary_to_integer(Input) -> ok end,
    integer_to_binary(erlang:monotonic_time(microsecond) - Before).

%% CPU-bound, allocation-free work: N iterations of a small recurrence.
spin(Input) -> spin(binary_to_integer(Input), 0).
spin(0, Acc) -> integer_to_binary(Acc);
spin(N, Acc) -> spin(N - 1, (Acc * 31 + N) rem 1000003).

%% A counter that checks each sender's messages arrive in send order.
start_counter(_) ->
    register(counter, spawn(fun() -> counter(#{}, 0, in_order) end)),
    <<>>.

counter(Last, Total, Order) ->
    receive
        {report, From} ->
            From ! {report, Total, Order},
            counter(Last, Total, Order);
        {Sender, Seq} ->
            Previous = case Last of #{Sender := P} -> P; _ -> 0 end,
            Next = case Seq =:= Previous + 1 of true -> Order; false -> out_of_order end,
            counter(Last#{Sender => Seq}, Total + 1, Next)
    end.

report(_) ->
    counter ! {report, self()},
    receive
        {report, Total, Order} ->
            <<(integer_to_binary(Total))/binary, ":", (atom_to_binary(Order, utf8))/binary>>
    after 5000 -> <<"timeout">>
    end.

%% Input is <<Sender, Count/binary>>: sends Count numbered messages from
%% Sender (a byte) to the bound name `counter`.
flood(<<Sender, Count/binary>>) -> flood(Sender, 1, binary_to_integer(Count)).
flood(_, Seq, Max) when Seq > Max -> <<"sent">>;
flood(Sender, Seq, Max) ->
    try counter ! {Sender, Seq} of
        _ -> flood(Sender, Seq + 1, Max)
    catch
        error:badarg -> <<"stopped">>
    end.
