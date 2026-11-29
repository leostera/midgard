%% Reaches into OTP (lists) and into a dependency application (dep).
-module(demo_util).
-export([greeting/0]).

greeting() -> list_to_binary(lists:reverse(dep:name())).
