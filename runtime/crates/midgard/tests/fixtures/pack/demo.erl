%% The packed application's entry: answers every request with a greeting
%% built by its helper, and the probe's empty frame with a 400.
-module(demo).
-export([handle/1]).

handle(<<1, _/binary>>) -> respond(200, demo_util:greeting());
handle(_) -> respond(400, <<"Bad request\n">>).

respond(Status, Body) -> <<2, Status:16, (byte_size(Body)):16, Body/binary>>.
