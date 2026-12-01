%% Loads, but crashes on every request, so its probe never answers.
-module(crashy).
-export([handle/1]).

handle(_Frame) -> erlang:error(boom).
