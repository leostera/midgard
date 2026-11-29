-module(echo).
-export([echo/1, crash/1, park/1]).

echo(Input) -> Input.
crash(_Input) -> erlang:error(boom).
park(_Input) -> receive never -> ok end.
