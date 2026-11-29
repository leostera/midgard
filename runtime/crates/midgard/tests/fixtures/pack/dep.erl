%% A dependency application's module. Tests rebuild it with -DNAME='"..."'
%% to change what the packed worker answers.
-module(dep).
-export([name/0]).

-ifndef(NAME).
-define(NAME, "olleh").
-endif.

name() -> ?NAME.
