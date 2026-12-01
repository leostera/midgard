-module(do_worker).
-include_lib("midgard/include/midgard.hrl").
-export([handle/1, handle_request/1]).

%% examples/erlang_worker's routes, then ones that wait on time, which a
%% Durable Object has to step out of the Isolate for.
handle(Input) -> midgard:serve(Input, fun handle_request/1).

handle_request(#midgard_request{method = <<"GET">>, path = <<"/">>}) ->
    text(200, <<"Hello Joe!">>);
handle_request(#midgard_request{method = <<"GET">>, path = <<"/hello">>}) ->
    text(200, <<"hello, world!">>);
handle_request(#midgard_request{method = <<"GET">>, path = <<"/hello/", Name/binary>>}) ->
    case valid_name(Name) of
        true -> text(200, <<"hello, ", Name/binary, "!">>);
        false -> not_found()
    end;
%% receive ... after: the process's own timeout.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/sleep/", Ms/binary>>}) ->
    Wait = binary_to_integer(Ms),
    receive after Wait -> ok end,
    text(200, <<"slept ", Ms/binary, " ms">>);
%% A BIF timer: erlang:send_after/3 to itself.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/later">>}) ->
    erlang:send_after(20, self(), done),
    receive done -> text(200, <<"done after 20 ms">>) end;
%% Two processes: each child waits its turn, then answers.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/relay">>}) ->
    Parent = self(),
    [spawn(fun() -> receive after Ms -> Parent ! {Ms, self()} end end) || Ms <- [30, 10]],
    First = receive {M1, _} -> M1 end,
    Second = receive {M2, _} -> M2 end,
    text(200, <<(integer_to_binary(First))/binary, " then ", (integer_to_binary(Second))/binary>>);
%% Two requests meet: /wait/NAME registers its process as NAME and waits;
%% /say/NAME/TEXT, another request, sends it TEXT.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/wait/", Name/binary>>}) ->
    true = register(binary_to_atom(Name), self()),
    receive {say, Text} -> text(200, <<"heard: ", Text/binary>>) end;
handle_request(#midgard_request{method = <<"GET">>, path = <<"/say/", Rest/binary>>}) ->
    {Name, Text} = split_slash(Rest, <<>>),
    case whereis(binary_to_atom(Name)) of
        undefined -> text(404, <<"nobody waits as ", Name/binary, "\n">>);
        Pid -> Pid ! {say, Text}, text(200, <<"said: ", Text/binary>>)
    end;
%% Waits on a message nothing sends.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/forever">>}) ->
    receive never -> text(200, <<"impossible">>) end;
handle_request(_Request) ->
    not_found().

text(Status, Body) -> #midgard_response{status = Status, body = Body}.

not_found() -> text(404, <<"Not found\n">>).

split_slash(<<"/", Rest/binary>>, Name) -> {Name, Rest};
split_slash(<<C, Rest/binary>>, Name) -> split_slash(Rest, <<Name/binary, C>>);
split_slash(<<>>, Name) -> {Name, <<>>}.

valid_name(<<>>) -> false;
valid_name(Name) -> no_slash(Name).

no_slash(<<>>) -> true;
no_slash(<<"/", _/binary>>) -> false;
no_slash(<<_, Rest/binary>>) -> no_slash(Rest).
