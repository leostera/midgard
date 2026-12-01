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
%% The Durable Object's SQLite database, through midgard_sqlite. Its data
%% outlives the Isolate: after eviction the count goes on where it was.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/visits">>}) ->
    schema(),
    {ok, [[Count]]} = midgard_sqlite:query(
        <<"INSERT INTO visits (id, count) VALUES (1, 1) "
          "ON CONFLICT (id) DO UPDATE SET count = count + 1 RETURNING count">>, []),
    text(200, <<"visit ", (integer_to_binary(Count))/binary>>);
handle_request(#midgard_request{method = <<"POST">>, path = <<"/notes">>, body = Body}) ->
    schema(),
    {ok, [[Id]]} = midgard_sqlite:query(
        <<"INSERT INTO notes (body, at) VALUES (?, unixepoch('subsec') * 1000) RETURNING id">>, [Body]),
    text(201, <<"note ", (integer_to_binary(Id))/binary, "\n">>);
handle_request(#midgard_request{method = <<"GET">>, path = <<"/notes">>}) ->
    schema(),
    {ok, Rows} = midgard_sqlite:query(<<"SELECT id, body FROM notes ORDER BY id DESC LIMIT 20">>, []),
    text(200, << <<(integer_to_binary(Id))/binary, ": ", Note/binary, "\n">> || [Id, Note] <- Rows >>);
%% Every kind of value there and back, column names included.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/sql/values">>}) ->
    {ok, {Columns, Rows}} = midgard_sqlite:query(
        <<"SELECT ? AS i, ? AS f, ? AS t, ? AS b, ? AS n, ? AS y">>,
        [-42, 1.5, <<"héllo"/utf8>>, {blob, <<0, 1, 255>>}, null, true], #{columns => true}),
    [<<"i">>, <<"f">>, <<"t">>, <<"b">>, <<"n">>, <<"y">>] = Columns,
    [[-42, 1.5, <<"héllo"/utf8>>, <<0, 1, 255>>, null, 1]] = Rows,
    text(200, <<"values round-trip">>);
%% A statement that fails is a value; one in a transaction undoes the rest.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/sql/rollback">>}) ->
    schema(),
    {ok, [[Before]]} = midgard_sqlite:query(<<"SELECT count(*) FROM notes">>, []),
    {error, {sql, _}} = midgard_sqlite:transaction(
        [{<<"INSERT INTO notes (body, at) VALUES ('ghost', 0)">>, []}, {<<"SELECT nope FROM nowhere">>, []}]),
    {ok, [[Before]]} = midgard_sqlite:query(<<"SELECT count(*) FROM notes">>, []),
    {error, {sql, Message}} = midgard_sqlite:query(<<"SELEKT 1">>, []),
    text(200, <<"rolled back; ", Message/binary>>);
%% A pid means nothing to SQLite, and never reaches it.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/sql/pid">>}) ->
    try midgard_sqlite:query(<<"SELECT ?">>, [self()]) of
        _ -> text(500, <<"a pid reached SQLite">>)
    catch error:badarg -> text(200, <<"badarg">>)
    end;
%% Waits on a message nothing sends.
handle_request(#midgard_request{method = <<"GET">>, path = <<"/forever">>}) ->
    receive never -> text(200, <<"impossible">>) end;
handle_request(_Request) ->
    not_found().

schema() ->
    {ok, _} = midgard_sqlite:transaction([
        {<<"CREATE TABLE IF NOT EXISTS visits (id INTEGER PRIMARY KEY, count INTEGER NOT NULL)">>, []},
        {<<"CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY, body TEXT NOT NULL, at INTEGER NOT NULL)">>, []}
    ]),
    ok.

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
