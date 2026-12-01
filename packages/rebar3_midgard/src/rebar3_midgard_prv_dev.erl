-module(rebar3_midgard_prv_dev).
-behaviour(provider).
-export([init/1, do/1, format_error/1]).

init(State) ->
    rebar3_midgard_run:provider(State, ?MODULE, dev, "Serve the worker and reload it on every save", []).

do(State) ->
    rebar3_midgard_run:run("dev", State, [packs, follows]).

format_error(Reason) ->
    rebar3_midgard_run:format_error(Reason).
