%% Compiled into demo's ebin but not listed in demo.app, so it never ships.
-module(stray).
-export([unused/0]).

unused() -> stray.
