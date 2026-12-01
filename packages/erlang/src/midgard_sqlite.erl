%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
%%
%% @doc An object's SQLite database (midgard RFD0012).
%%
%% This is an ordinary NIF stub module. The host running the Isolate binds it
%% (libbeam RFD0005): on Cloudflare, a Durable Object's SQLite storage. Where
%% no host binds it, it doesn't load: in a libbeam Isolate its calls are
%% denied, and on the BEAM its on_load fails.
%%
%% Values cross as follows:
%%
%% <ul>
%% <li>an integer within +-(2^53 - 1) binds as `INTEGER';</li>
%% <li>a float as `REAL';</li>
%% <li>a binary as UTF-8 `TEXT';</li>
%% <li>`{blob, Binary}' as `BLOB';</li>
%% <li>`null' as `NULL';</li>
%% <li>`true' and `false' as 1 and 0.</li>
%% </ul>
%%
%% Anything else raises `badarg'. A row comes back as a list of values in
%% column order: integers, floats, binaries (for `TEXT' and `BLOB') and `null'.
%%
%% Writes made while the object handles one event commit together, and no
%% response leaves before they are durable.
-module(midgard_sqlite).
-export([query/2, query/3, transaction/1]).
-on_load(init/0).

-type value() :: integer() | float() | binary() | {blob, binary()} | null | boolean().
-type row() :: [integer() | float() | binary() | null].
-type error() :: {error, {sql, binary()}}.
-export_type([value/0, row/0, error/0]).

init() -> erlang:load_nif("midgard_platform", 0).

%% @doc Runs one statement with its `?' parameters.
-spec query(iodata(), [value()]) -> {ok, [row()]} | error().
query(_Sql, _Params) -> erlang:nif_error(not_loaded).

%% @doc As query/2. With `#{columns => true}', the column names come first.
-spec query(iodata(), [value()], #{columns => boolean()}) ->
    {ok, [row()] | {[binary()], [row()]}} | error().
query(_Sql, _Params, _Options) -> erlang:nif_error(not_loaded).

%% @doc Runs statements in one transaction: all of them, or none. No Erlang
%% code runs between them.
-spec transaction([{iodata(), [value()]}]) -> {ok, [[row()]]} | error().
transaction(_Statements) -> erlang:nif_error(not_loaded).
