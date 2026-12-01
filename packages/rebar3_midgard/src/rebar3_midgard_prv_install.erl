-module(rebar3_midgard_prv_install).
-behaviour(provider).
-export([init/1, do/1, format_error/1]).

init(State) ->
    rebar3_midgard_run:provider(State, ?MODULE, install, "Download the midgard binary this project pins", []).

%% Prints the binary's path, downloading it first when it isn't cached.
do(State) ->
    case rebar3_midgard_run:find(State) of
        {ok, Binary} ->
            rebar_api:console("~ts", [Binary]),
            {ok, State};
        {error, _} = Error ->
            Error
    end.

format_error(Reason) ->
    rebar3_midgard_run:format_error(Reason).
