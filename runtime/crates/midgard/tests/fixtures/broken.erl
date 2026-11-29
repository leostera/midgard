%% Calls a function no module provides. libbeam admits the group (a missing
%% module raises undef when called, as in OTP), so the probe refuses it.
-module(broken).
-export([handle/1]).
handle(Input) -> nowhere:to_be_found(Input).
