#!/usr/bin/env escript
%% What shaking would keep of a packed artifact: the modules reachable from
%% its entrypoint, written out as a new artifact.
%%
%%   reach.escript ARTIFACT OUT imports|functions|dynamic
%%
%% imports   follows every module a reachable module imports.
%% functions follows calls from reachable functions only (local, remote and
%%           fun captures), then keeps each module with a reachable function.
%% dynamic   functions, plus all exports of any module a reachable function
%%           names as an atom: what protocol dispatch and apply/3 on a literal
%%           module reach (but not names computed at run time).
main([Artifact, Out, Mode]) ->
    Manifest = json:decode(read(filename:join(Artifact, "manifest.json"))),
    Modules = maps:get(<<"modules">>, Manifest),
    Paths = maps:from_list([{binary_to_atom(maps:get(<<"name">>, M)),
                             %% A binary would be read as the module's bytes, not its file name.
                             filename:join(Artifact, binary_to_list(maps:get(<<"path">>, M)))} || M <- Modules]),
    #{<<"module">> := EntryModule, <<"function">> := EntryFunction} = maps:get(<<"entrypoint">>, Manifest),
    Entry = binary_to_atom(EntryModule),
    Kept = case list_to_atom(Mode) of
        imports -> modules([Entry], Paths, #{});
        Functions -> loadable(functions([{Entry, binary_to_atom(EntryFunction), 1}], Paths, Functions, #{}, #{}), Paths)
    end,
    Keep = [M || M <- Modules, maps:is_key(binary_to_atom(maps:get(<<"name">>, M)), Kept)],
    ok = filelib:ensure_path(filename:join(Out, "modules")),
    [{ok, _} = file:copy(filename:join(Artifact, maps:get(<<"path">>, M)), filename:join(Out, maps:get(<<"path">>, M)))
     || M <- Keep],
    ok = file:write_file(filename:join(Out, "manifest.json"), json:encode(Manifest#{<<"modules">> => Keep})),
    Bytes = lists:sum([maps:get(<<"size">>, M) || M <- Keep]),
    io:format("~s: ~b of ~b modules, ~.1f MB of BEAM~n", [Mode, length(Keep), length(Modules), Bytes / 1.0e6]).

modules([], _Paths, Seen) -> Seen;
modules([M | Rest], Paths, Seen) when is_map_key(M, Seen) -> modules(Rest, Paths, Seen);
modules([M | Rest], Paths, Seen) ->
    case Paths of
        #{M := Path} ->
            {ok, {_, [{imports, Imports}]}} = beam_lib:chunks(Path, [imports]),
            modules([I || {I, _, _} <- Imports] ++ Rest, Paths, Seen#{M => true});
        #{} -> modules(Rest, Paths, Seen)
    end.

%% Reachable functions, from a worklist of MFAs; Code caches disassembly.
functions([], _Paths, _Mode, Seen, _Code) ->
    maps:from_keys(lists:usort([M || {M, _, _} <- maps:keys(Seen)] ++ [M || {exports, M} <- maps:keys(Seen)]), true);
functions([MFA | Rest], Paths, Mode, Seen, Code) when is_map_key(MFA, Seen) -> functions(Rest, Paths, Mode, Seen, Code);
functions([{exports, M} = Key | Rest], Paths, Mode, Seen, Code0) ->
    {Module, Code} = disassembled(M, Paths, Code0),
    functions(maps:get(exports, Module) ++ Rest, Paths, Mode, Seen#{Key => true}, Code);
functions([{M, F, A} = MFA | Rest], Paths, Mode, Seen, Code0) ->
    case Paths of
        #{M := _} ->
            {Module, Code} = disassembled(M, Paths, Code0),
            case Module of
                #{{F, A} := Body} -> functions(callees(M, Body, Mode, Paths, Code) ++ Rest, Paths, Mode, Seen#{MFA => true}, Code);
                #{} -> functions(Rest, Paths, Mode, Seen, Code)
            end;
        #{} -> functions(Rest, Paths, Mode, Seen, Code0)
    end.

disassembled(M, _Paths, Code) when is_map_key(M, Code) -> {maps:get(M, Code), Code};
disassembled(M, Paths, Code) ->
    {beam_file, M, Exports, _, _, Functions} = beam_disasm:file(maps:get(M, Paths)),
    Module = maps:from_list([{{F, A}, Body} || {function, F, A, _, Body} <- Functions]),
    Exported = Module#{exports => [{M, F, A} || {F, A, _} <- Exports]},
    {Exported, Code#{M => Exported}}.

callees(M, Body, Mode, Paths, Code) -> walk(Body, M, Mode, Paths, Code, []).

walk({extfunc, M, F, A}, _Self, _Mode, _Paths, _Code, Acc) -> [{M, F, A} | Acc];
walk({Self, F, A}, Self, _Mode, _Paths, _Code, Acc) when is_atom(F), is_integer(A) -> [{Self, F, A} | Acc];
walk({literal, Term}, Self, Mode, Paths, Code, Acc) -> literal(Term, Self, Mode, Paths, Code, Acc);
walk({atom, Name}, _Self, dynamic, Paths, _Code, Acc) when is_map_key(Name, Paths) -> [{exports, Name} | Acc];
walk(Tuple, Self, Mode, Paths, Code, Acc) when is_tuple(Tuple) -> walk(tuple_to_list(Tuple), Self, Mode, Paths, Code, Acc);
walk([H | T], Self, Mode, Paths, Code, Acc) -> walk(T, Self, Mode, Paths, Code, walk(H, Self, Mode, Paths, Code, Acc));
walk(_, _Self, _Mode, _Paths, _Code, Acc) -> Acc.

%% Fun captures (&Mod.fun/1) live in literals; so do module names in dynamic mode.
literal(Fun, _Self, _Mode, _Paths, _Code, Acc) when is_function(Fun) ->
    case erlang:fun_info(Fun, type) of
        {type, external} ->
            {module, M} = erlang:fun_info(Fun, module), {name, F} = erlang:fun_info(Fun, name),
            {arity, A} = erlang:fun_info(Fun, arity), [{M, F, A} | Acc];
        _ -> Acc
    end;
literal(Atom, _Self, dynamic, Paths, _Code, Acc) when is_atom(Atom), is_map_key(Atom, Paths) -> [{exports, Atom} | Acc];
literal(Tuple, Self, Mode, Paths, Code, Acc) when is_tuple(Tuple) -> literal(tuple_to_list(Tuple), Self, Mode, Paths, Code, Acc);
literal(Map, Self, Mode, Paths, Code, Acc) when is_map(Map) -> literal(maps:to_list(Map), Self, Mode, Paths, Code, Acc);
literal([H | T], Self, Mode, Paths, Code, Acc) -> literal(T, Self, Mode, Paths, Code, literal(H, Self, Mode, Paths, Code, Acc));
literal(_, _Self, _Mode, _Paths, _Code, Acc) -> Acc.

%% libbeam loads a module only if every external fun literal in it (&M.f/1,
%% reached or not) names a module it has: keep those too, to a fixpoint.
loadable(Kept, Paths) -> loadable(maps:keys(Kept), Kept, Paths).
loadable([], Kept, _Paths) -> Kept;
loadable([M | Rest], Kept, Paths) ->
    {beam_file, M, _, _, _, Functions} = beam_disasm:file(maps:get(M, Paths)),
    Named = lists:usort([N || {N, _, _} <- literal(Functions, M, functions, Paths, #{}, []), is_map_key(N, Paths)]),
    New = [N || N <- Named, not is_map_key(N, Kept)],
    loadable(New ++ Rest, maps:merge(Kept, maps:from_keys(New, true)), Paths).

read(Path) -> {ok, Bytes} = file:read_file(Path), Bytes.
