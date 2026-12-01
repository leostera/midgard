-module(rebar3_midgard_prv_logout).
-behaviour(provider).
-export([init/1, do/1, format_error/1]).

init(State) ->
    rebar3_midgard_run:provider(State, ?MODULE, logout, "Revoke this machine's sign-in and forget it", []).

do(State) ->
    rebar3_midgard_run:run("logout", State, []).

format_error(Reason) ->
    rebar3_midgard_run:format_error(Reason).
