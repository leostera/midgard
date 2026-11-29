%% Needs a module no application provides.
-module(needy).
-export([handle/1]).

handle(Frame) -> nowhere:to_be_found(Frame).
