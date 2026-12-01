-module(rebar3_midgard).
-export([init/1]).

-define(PROVIDERS, [rebar3_midgard_prv_dev, rebar3_midgard_prv_pack, rebar3_midgard_prv_deploy,
                    rebar3_midgard_prv_install, rebar3_midgard_prv_login, rebar3_midgard_prv_logout]).

init(State) ->
    lists:foldl(fun(Provider, {ok, Acc}) -> Provider:init(Acc) end, {ok, State}, ?PROVIDERS).
