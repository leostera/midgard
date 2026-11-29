%% A worker that speaks midgard.bytes.v1 by hand and calls only erlang BIFs,
%% so its artifact needs no other module (not even lists). Compiled with -DVERSION=1 and -DVERSION=2.
-module(demo).
-export([handle/1, now/1, echo/1]).

-ifndef(VERSION).
-define(VERSION, 1).
-endif.

handle(<<1, MethodSize:8, PathSize:16, QuerySize:16, HeaderCount:8, BodySize:16, Rest/binary>>) ->
    <<Method:MethodSize/binary, Path:PathSize/binary, Query:QuerySize/binary, Tail/binary>> = Rest,
    {Headers, Body} = headers(HeaderCount, Tail, []),
    BodySize = byte_size(Body),
    route(Method, Path, Query, Headers, Body);
handle(_) ->
    respond(400, <<"bad request">>).

headers(0, Rest, Acc) -> {Acc, Rest};
headers(N, <<NameSize:8, ValueSize:16, Name:NameSize/binary, Value:ValueSize/binary, Rest/binary>>, Acc) ->
    headers(N - 1, Rest, [{Name, Value} | Acc]).

route(<<"GET">>, <<"/">>, _, _, _) -> respond(200, <<"v", (integer_to_binary(?VERSION))/binary>>);
route(<<"POST">>, <<"/echo">>, _, _, Body) -> respond(200, Body);
route(_, <<"/query">>, Query, _, _) -> respond(200, Query);
route(_, <<"/header">>, Name, Headers, _) ->
    case find(Name, Headers) of
        {ok, Value} -> respond(200, Value);
        error -> respond(404, <<>>)
    end;
route(_, <<"/status">>, Code, _, _) -> respond(binary_to_integer(Code), <<>>);
route(_, <<"/crash">>, _, _, _) -> erlang:error(boom);
route(_, <<"/park">>, _, _, _) -> receive never -> ok end;
route(_, <<"/sleep">>, Ms, _, _) -> receive after binary_to_integer(Ms) -> respond(200, <<"slept">>) end;
route(_, <<"/garbage">>, _, _, _) -> <<"not a frame">>;
route(_, <<"/hog">>, _, _, _) -> respond(200, integer_to_binary(length(grow(10000000, []))));
%% A process that registers a name has escaped its call's family; when it
%% then exceeds the memory limit, libbeam closes the whole Isolate.
route(_, <<"/spawn-hog">>, _, _, _) ->
    spawn(fun() -> register(hog, self()), length(grow(10000000, [])) end),
    respond(200, <<"spawned">>);
route(_, _, _, _, _) -> respond(404, <<"not found">>).

find(_, []) -> error;
find(Name, [{Name, Value} | _]) -> {ok, Value};
find(Name, [_ | Rest]) -> find(Name, Rest).

grow(0, Acc) -> Acc;
grow(N, Acc) -> grow(N - 1, [N | Acc]).

respond(Status, Body) -> <<2, Status:16, (byte_size(Body)):16, Body/binary>>.

now(_) -> integer_to_binary(erlang:system_time(millisecond)).
echo(Input) -> Input.
