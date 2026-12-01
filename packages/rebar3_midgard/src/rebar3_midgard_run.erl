%% What every `rebar3 midgard` command does (RFD0010): find the `midgard`
%% binary the project pins in `rebar.config`, downloading it the first time,
%% and run one of its commands in the project. Arguments after `--` go to
%% the binary, as in `rebar3 midgard dev -- --listen 127.0.0.1:4000`.
-module(rebar3_midgard_run).

-export([provider/5, find/1, run/3, format_error/1, flags/2, settings/1]).


-define(KEYS, [version, entry, function, protocol]).
-define(PROTOCOLS, ["midgard.bytes.v1", "raw.bytes.v1"]).

%% A `rebar3 midgard Name` provider in `Module`.
provider(State, Module, Name, Description, Deps) ->
    Provider = providers:create([
        {name, Name},
        {namespace, midgard},
        {module, Module},
        {bare, true},
        {deps, Deps},
        {opts, []},
        {short_desc, Description},
        {desc, Description ++ ". Arguments after -- go to `midgard " ++ atom_to_list(Name) ++ "`; "
               "`rebar3 midgard " ++ atom_to_list(Name) ++ " -- --help` lists them."},
        {example, "rebar3 midgard " ++ atom_to_list(Name)}
    ]),
    {ok, rebar_state:add_provider(State, Provider)}.

%% Runs `midgard Command`. With `packs`, the project's worker settings, its
%% profile and this OTP come first, so the binary packs what rebar3 built;
%% with `follows`, the binary exits when rebar3 does, however it exits.
run(Command, State, Options) ->
    case prepare(State) of
        {ok, Binary, Worker} ->
            {_, Rest} = rebar_state:command_parsed_args(State),
            Switches = [S || lists:member(follows, Options), S <- ["--exit-on-stdin-close"], not lists:member(S, Rest)],
            Flags = case lists:member(packs, Options) of
                true -> flags(Worker, profile(State)) ++ midgard_bin:toolchain();
                false -> []
            end,
            Args = [Command | Switches ++ without(Flags, Rest) ++ Rest],
            case midgard_bin:run(Binary, Args, rebar_dir:root_dir(State)) of
                0 -> {ok, State};
                Status -> {error, {?MODULE, {exited, Command, Status}}}
            end;
        {error, _} = Error ->
            Error
    end.

%% The binary the project pins, downloaded when it isn't cached yet.
find(State) ->
    case prepare(State) of
        {ok, Binary, _Worker} -> {ok, Binary};
        {error, _} = Error -> Error
    end.

prepare(State) ->
    case settings(rebar_state:get(State, midgard, [])) of
        {ok, Pin, Worker} ->
            Report = fun(Line) -> rebar_api:console("~ts", [Line]) end,
            case midgard_bin:find(Pin, Report) of
                {ok, Binary} -> {ok, Binary, Worker};
                {error, Message} -> {error, {?MODULE, {message, Message}}}
            end;
        {error, Message} ->
            {error, {?MODULE, {message, Message}}}
    end.

format_error({exited, Command, Status}) ->
    io_lib:format("midgard ~ts exited with status ~B", [Command, Status]);
format_error({message, Message}) ->
    Message.

%% The pin, and the worker settings as `midgard` flags. Without a pin, the
%% plugin's own MAJOR.MINOR.
settings(Config) ->
    case [Key || {Key, _} <- Config, not lists:member(Key, ?KEYS)] of
        [] ->
            case pin(proplists:get_value(version, Config, own_version())) of
                {ok, Pin} ->
                    case worker(Config) of
                        {ok, Worker} -> {ok, Pin, Worker};
                        {error, _} = Error -> Error
                    end;
                {error, _} = Error ->
                    Error
            end;
        Unknown ->
            failure("{midgard, [...]} in rebar.config doesn't take ~ts; it takes ~ts",
                    [join(Unknown), join(?KEYS)])
    end.

pin(Version) when is_list(Version); is_binary(Version) ->
    case re:run(Version, "^[0-9]+\\.[0-9]+$") of
        {match, _} -> {ok, Version};
        nomatch -> failure("{version, ~tp} in rebar.config must be MAJOR.MINOR, such as \"0.6\"", [Version])
    end;
pin(Version) ->
    failure("{version, ~tp} in rebar.config must be MAJOR.MINOR, such as \"0.6\"", [Version]).

own_version() ->
    _ = application:load(rebar3_midgard),
    {ok, Vsn} = application:get_key(rebar3_midgard, vsn),
    [Major, Minor | _] = string:split(Vsn, ".", all),
    Major ++ "." ++ Minor.

worker(Config) ->
    Checks = [{entry, fun erlang:is_atom/1, "a module"},
              {function, fun erlang:is_atom/1, "a function name, such as handle"},
              {protocol, fun(P) -> lists:member(P, ?PROTOCOLS) end, "\"midgard.bytes.v1\" or \"raw.bytes.v1\""}],
    lists:foldl(
        fun(_, {error, _} = Error) -> Error;
           ({Key, Valid, Expected}, {ok, Acc}) ->
                case proplists:lookup(Key, Config) of
                    none -> {ok, Acc};
                    {Key, Value} ->
                        case Valid(Value) of
                            true -> {ok, [{Key, Value} | Acc]};
                            false -> failure("{~ts, ~tp} in rebar.config must be ~ts", [Key, Value, Expected])
                        end
                end
        end, {ok, []}, Checks).

%% `midgard` flags for a worker's settings and a rebar3 profile.
flags(Worker, Profile) ->
    Values = [{"--entry", entry}, {"--function", function}, {"--protocol", protocol}],
    Settings = lists:append([[Flag, text(Value)] || {Flag, Key} <- Values, {_, Value} <- [lists:keyfind(Key, 1, Worker)]]),
    Settings ++ ["--env", Profile].

profile(State) ->
    case rebar_state:current_profiles(State) of
        [default] -> "default";
        Profiles -> atom_to_list(lists:last(Profiles))
    end.

%% Drops each of our flag-and-value pairs that the arguments give too.
without([Flag, Value | Rest], Given) ->
    Named = [hd(string:split(Arg, "=")) || Arg <- Given],
    case lists:member(Flag, Named) of
        true -> without(Rest, Given);
        false -> [Flag, Value | without(Rest, Given)]
    end;
without([], _Given) ->
    [].

text(Value) when is_atom(Value) -> atom_to_list(Value);
text(Value) when is_binary(Value) -> binary_to_list(Value);
text(Value) -> Value.

join(Atoms) ->
    lists:join(", ", [atom_to_list(A) || A <- Atoms]).

failure(Format, Args) ->
    {error, unicode:characters_to_binary(io_lib:format(Format, Args))}.
