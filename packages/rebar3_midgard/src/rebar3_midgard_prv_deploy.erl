-module(rebar3_midgard_prv_deploy).
-behaviour(provider).
-export([init/1, do/1, format_error/1]).

init(State) ->
    rebar3_midgard_run:provider(State, ?MODULE, deploy, "Deploy the worker and print its URL", []).

do(State) ->
    rebar3_midgard_run:run("deploy", State, [packs]).

format_error(Reason) ->
    rebar3_midgard_run:format_error(Reason).
