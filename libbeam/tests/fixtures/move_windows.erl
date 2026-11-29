%% Regression fixture for the loader's fused register-window moves.
%%
%% Each srcN/N function keeps its arguments in Y registers across a call, then
%% tail-calls with them in reverse order: the compiler emits consecutive
%% `move {y,I} {x,J}` with ascending I, which the loader fuses into
%% move_src_window2/3/4. Saving the arguments before the call emits the x→y
%% counterparts, move_window2..5. Every value is distinct, so any misdecoded
%% operand shows up in the result.
-module(move_windows).
-export([run/1]).

run(Input) ->
    N = byte_size(Input), % keeps the values opaque to the compiler
    <<(src2(N + 1, N + 2))/binary, (src3(N + 1, N + 2, N + 3))/binary,
      (src4(N + 1, N + 2, N + 3, N + 4))/binary,
      (src5(N + 1, N + 2, N + 3, N + 4, N + 5))/binary>>.

src2(A, B) -> barrier(), out(B, A).
src3(A, B, C) -> barrier(), out(C, B, A).
src4(A, B, C, D) -> barrier(), out(D, C, B, A).
src5(A, B, C, D, E) -> barrier(), out(E, D, C, B, A).

out(A, B) -> <<A, B>>.
out(A, B, C) -> <<A, B, C>>.
out(A, B, C, D) -> <<A, B, C, D>>.
out(A, B, C, D, E) -> <<A, B, C, D, E>>.

barrier() -> ok.
