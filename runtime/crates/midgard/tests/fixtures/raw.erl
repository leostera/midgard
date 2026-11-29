%% A raw.bytes.v1 worker: bytes in, bytes out.
-module(raw).
-export([handle/1]).
handle(Input) -> <<"raw:", Input/binary>>.
