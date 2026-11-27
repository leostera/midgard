-module(binding_service).
-export([start/1, start_idle/1, check/1, alive/1]).

%% Registers the name this Isolate exposes. The server keeps what it receives.
start(_) ->
    register(my_service, spawn(fun() -> loop([]) end)),
    <<>>.

start_idle(_) -> <<>>.

loop(Messages) ->
    receive
        {received, From} -> From ! {received, lists_reverse(Messages, [])}, loop(Messages);
        {ping, Payload} -> client_inbox ! {pong, Payload}, loop(Messages);
        burn -> burn(0);
        Message -> loop([Message | Messages])
    end.

burn(N) -> burn(N + 1).

lists_reverse([H | T], Acc) -> lists_reverse(T, [H | Acc]);
lists_reverse([], Acc) -> Acc.

%% The atom is compared by name: it never appears in this module.
check(Payload) ->
    my_service ! {received, self()},
    Messages = receive {received, Received} -> Received end,
    case Messages of
        [{hello, Payload, [Atom, 1.5, #{k := v}, 123456789012345678901234567890, {nested, [1, 2 | tail]}]}] ->
            case atom_to_binary(Atom, utf8) of
                <<"fresh_atom_from_client">> -> <<"ok">>;
                _ -> <<"wrong atom">>
            end;
        _ -> <<"unexpected messages">>
    end.

alive(_) ->
    case whereis(my_service) of
        undefined -> <<"gone">>;
        _ -> <<"alive">>
    end.
