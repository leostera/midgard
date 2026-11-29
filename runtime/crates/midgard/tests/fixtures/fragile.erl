%% Crashes on the empty probe frame, so it never goes live.
-module(fragile).
-export([handle/1]).
handle(<<1, _/binary>>) -> <<2, 0, 200, 0, 0>>.
