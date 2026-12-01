-module(rebar3_midgard_prv_login).
-behaviour(provider).
-export([init/1, do/1, format_error/1]).

init(State) ->
    rebar3_midgard_run:provider(State, ?MODULE, login, "Sign this machine in to the hosted platform", []).

do(State) ->
    rebar3_midgard_run:run("login", State, []).

format_error(Reason) ->
    rebar3_midgard_run:format_error(Reason).
