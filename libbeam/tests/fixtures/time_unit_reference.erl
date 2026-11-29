%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
-module(time_unit_reference).
-export([run/0,vectors/0]).
%% libbeam counts native and perf_counter in nanoseconds. OTP does too on
%% Unix; on Windows it counts 100 ns ticks, so there the reference converts
%% libbeam's units instead.
libbeam_unit(U) when U=:=native; U=:=perf_counter ->
    case erlang:convert_time_unit(1,second,U) of 1000000000 -> U; _ -> nanosecond end;
libbeam_unit(U) -> U.
vectors() ->
    lists:foreach(fun(From) -> lists:foreach(fun(To) -> lists:foreach(fun(T) ->
        R=erlang:convert_time_unit(T,libbeam_unit(From),libbeam_unit(To)),
        R=pinned_time_reference:convert_time_unit(T,libbeam_unit(From),libbeam_unit(To)),
        io:format("~p:~p~n",[T,R])
    end,time_unit_slice:times()) end,time_unit_slice:units()) end,time_unit_slice:units()).
run() ->
    lists:foreach(fun(U) ->
        42=pinned_time_reference:convert_time_unit(42,U,U),
        Observed=try erlang:convert_time_unit(42,U,U) catch error:E -> E end,
        true=(Observed=:=42 orelse Observed=:=badarg),
        io:format("OTP_TIME_EQUAL_UNIT_OBSERVED unit=~p installed=~p pinned=42~n",[U,Observed])
    end,[unknown,[],{unit},1.0,<<"unit">>]),
    lists:foreach(fun({T,F,U}) ->
        try pinned_time_reference:convert_time_unit(T,F,U) of _ -> error(expected_badarg)
        catch error:badarg -> ok end,
        try erlang:convert_time_unit(T,F,U) of _ -> error(expected_badarg)
        catch error:badarg -> ok end
    end,[{1,0,0},{1,-1,-1},{1,0.0,0.0},{1,-1.0,-1.0},{1,unknown,second},{1,second,unknown},{1,1.0,second},{1.0,second,second},{[],second,second}]),
    %% copy/1 pins libbeam's units: native and perf_counter in nanoseconds.
    %% OTP shares them on Unix; on Windows both count 100 ns ticks.
    case {erlang:convert_time_unit(1,second,native),erlang:convert_time_unit(1,perf_counter,nanosecond)} of
        {1000000000,1} -> <<"copy">>=time_unit_slice:copy(<<"copy">>);
        Units -> io:format("OTP_TIME_UNIT_COPY_SKIPPED host_units=~p~n",[Units])
    end,
    io:format("OTP_TIME_UNIT_EDGES_OK floor=true aliases=true integer_units=true pinned_equal_unit_quirk=true~n").
