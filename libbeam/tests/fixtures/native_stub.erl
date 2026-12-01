%% SPDX-License-Identifier: Apache-2.0
%% Copyright 2026 Leandro Ostera <leandro@ostera.io>
%% A NIF stub module, as a guest ships it (libbeam RFD0005). Its host binds it.
-module(native_stub).
-export([echo/1, fail/0, silent/0, fresh/0, unbound/1]).
-on_load(init/0).

init() -> erlang:load_nif("native_host", 0).

echo(_Term) -> erlang:nif_error(not_loaded).
fail() -> erlang:nif_error(not_loaded).
silent() -> erlang:nif_error(not_loaded).
fresh() -> erlang:nif_error(not_loaded).
unbound(_Term) -> erlang:nif_error(not_loaded).
