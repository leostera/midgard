-module(rebar3_midgard_prv_pack).
-behaviour(provider).
-export([init/1, do/1, format_error/1]).

init(State) ->
    rebar3_midgard_run:provider(State, ?MODULE, pack, "Compile the project and pack it into an artifact", [{default, compile}]).

do(State) ->
    rebar3_midgard_run:run("pack", State, [packs]).

format_error(Reason) ->
    rebar3_midgard_run:format_error(Reason).
