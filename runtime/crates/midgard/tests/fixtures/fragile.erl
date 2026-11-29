%% Answers a frame it can't parse, as the SDKs do, but fails every request,
%% so only a probe that sends a real request keeps it from going live.
-module(fragile).
-export([handle/1]).
handle(<<1, _/binary>>) -> erlang:error(boom);
handle(_) -> <<2, 1, 144, 0, 0>>.
