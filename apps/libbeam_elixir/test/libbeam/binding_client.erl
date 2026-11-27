-module(binding_client).
-export([noop/1, send/1, send_pid/1, missing/1, register_bound/1, burn/1, ping/1]).

noop(_) -> <<>>.

send(Payload) ->
    Atom = binary_to_atom(<<"fresh_atom_from_client">>, utf8),
    attempt(fun() ->
        my_service ! {hello, Payload, [Atom, 1.5, #{k => v}, 123456789012345678901234567890, {nested, [1, 2 | tail]}]}
    end).

%% A PID means nothing in another Isolate.
send_pid(_) -> attempt(fun() -> my_service ! {reply_to, self()} end).

missing(_) -> attempt(fun() -> other_service ! hello end).

register_bound(_) ->
    try register(my_service, self()) of
        true -> <<"registered">>
    catch
        error:badarg -> <<"badarg">>
    end.

burn(_) -> attempt(fun() -> my_service ! burn end).

%% Replies travel through the service's own binding back to this Isolate.
ping(Payload) ->
    register(client_inbox, self()),
    my_service ! {ping, Payload},
    receive
        {pong, Reply} -> <<"pong:", Reply/binary>>
    after 5000 -> <<"timeout">>
    end.

attempt(Send) ->
    try Send() of
        _ -> <<"sent">>
    catch
        error:badarg -> <<"badarg">>
    end.
