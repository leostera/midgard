%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
-module(literal_dispatch_impl).
-export([echo/1, reverse/1]).
echo(Payload) -> Payload.
reverse(Payload) -> reverse(Payload, <<>>).
reverse(<<Byte, Rest/binary>>, Reversed) -> reverse(Rest, <<Byte, Reversed/binary>>);
reverse(<<>>, Reversed) -> Reversed.
