%% Finds, downloads and runs the `midgard` binary for the front doors
%% (RFD0010): the Mix archive `midgard_cli` and the rebar3 plugin
%% `rebar3_midgard`. It is written once, here; midgard_cli carries a copy at
%% apps/midgard_cli/src/midgard_bin.erl, because Hex packages can't hold
%% symlinks, and its tests fail when the copy differs from this file.
%%
%% `MIDGARD_BIN`, when set, names the binary. Otherwise the version a project
%% pins is looked up in the cache, `bin/VERSION/` under
%% `filename:basedir(user_cache, "midgard")`, and downloaded from the GitHub
%% release when it's missing. The PATH is never consulted, so a binary of
%% another version is never picked by accident. A download is used only after
%% its archive matched the release's SHA256SUMS and the binary it holds ran.
%%
%% Runs on any OTP a rebar3 or Mix of today runs on, so no `maybe`.
-module(midgard_bin).

-export([find/2, release/1, target/0, target/3, cache_dir/0, run/3, toolchain/0]).
-export([checksum/2, archive_name/2]).

-define(RELEASES, "https://github.com/leostera/midgard/releases/download").
-define(PROFILE, midgard_bin).

%% The binary for the version `Pin` names, downloading it when it's missing.
%% `Report` is called with one line when a download finishes. Errors are
%% sentences to show as they are.
-spec find(string() | binary(), fun((unicode:chardata()) -> term())) -> {ok, file:filename()} | {error, binary()}.
find(Pin, Report) ->
    case os:getenv("MIDGARD_BIN") of
        Path when is_list(Path), Path =/= "" ->
            case filelib:is_regular(Path) of
                true -> {ok, Path};
                false -> failure("MIDGARD_BIN is ~ts, which isn't a file", [Path])
            end;
        _ ->
            case {release(Pin), target()} of
                {{ok, Version}, {ok, Target}} -> cached_or_download(Version, Target, Report);
                {{error, _} = Error, _} -> Error;
                {_, {error, _} = Error} -> Error
            end
    end.

%% The release a pin names: releases are MAJOR.MINOR, so "0.6" and "0.6.0"
%% both name 0.6.0, and there is no 0.6.1.
-spec release(string() | binary()) -> {ok, string()} | {error, binary()}.
release(Pin) when is_binary(Pin) -> release(unicode:characters_to_list(Pin));
release(Pin) when is_list(Pin) ->
    case re:run(Pin, "^([0-9]+)\\.([0-9]+)(\\.([0-9]+))?$", [{capture, [1, 2, 4], list}]) of
        {match, [Major, Minor, Patch]} when Patch =:= ""; Patch =:= "0" ->
            {ok, integer_to_list(list_to_integer(Major)) ++ "." ++ integer_to_list(list_to_integer(Minor)) ++ ".0"};
        {match, _} ->
            failure("midgard ~ts doesn't exist: releases are MAJOR.MINOR, such as \"0.6\"", [Pin]);
        nomatch ->
            failure("~tp isn't a midgard version: expected MAJOR.MINOR, such as \"0.6\"", [Pin])
    end;
release(Pin) ->
    failure("~tp isn't a midgard version: expected MAJOR.MINOR, such as \"0.6\"", [Pin]).

%% The release target this machine runs.
-spec target() -> {ok, string()} | {error, binary()}.
target() ->
    target(os:type(), erlang:system_info(system_architecture), os:getenv("PROCESSOR_ARCHITECTURE", "")).

-spec target({atom(), atom()}, string(), string()) -> {ok, string()} | {error, binary()}.
target({unix, darwin}, Architecture, _) ->
    case cpu(Architecture) of
        {ok, Cpu} -> {ok, Cpu ++ "-apple-darwin"};
        error -> unsupported(Architecture)
    end;
target({unix, linux}, Architecture, _) ->
    case {cpu(Architecture), string:find(Architecture, "musl")} of
        {{ok, Cpu}, nomatch} -> {ok, Cpu ++ "-unknown-linux-gnu"};
        _ -> unsupported(Architecture)
    end;
target({win32, _}, _, Processor) when Processor =:= "AMD64"; Processor =:= "ARM64" ->
    %% Windows on Arm runs the x86_64 build under emulation.
    {ok, "x86_64-pc-windows-msvc"};
target(_, Architecture, _) ->
    unsupported(Architecture).

cpu(Architecture) ->
    case string:split(Architecture, "-") of
        [Cpu | _] when Cpu =:= "x86_64"; Cpu =:= "amd64" -> {ok, "x86_64"};
        [Cpu | _] when Cpu =:= "aarch64"; Cpu =:= "arm64" -> {ok, "aarch64"};
        _ -> error
    end.

unsupported(Architecture) ->
    failure(
        "midgard has no download for ~ts. Build it with `cargo install --locked --git "
        "https://github.com/leostera/midgard midgard`, then set MIDGARD_BIN to it",
        [Architecture]).

%% Where downloaded binaries live, one directory per version.
-spec cache_dir() -> file:filename().
cache_dir() ->
    filename:join(filename:basedir(user_cache, "midgard"), "bin").

executable() ->
    case os:type() of
        {win32, _} -> "midgard.exe";
        _ -> "midgard"
    end.

archive_name(Version, Target) ->
    Extension = case lists:suffix("-windows-msvc", Target) of
        true -> ".zip";
        false -> ".tar.gz"
    end,
    "midgard-v" ++ Version ++ "-" ++ Target ++ Extension.

cached_or_download(Version, Target, Report) ->
    Directory = filename:join(cache_dir(), Version),
    Binary = filename:join(Directory, executable()),
    case filelib:is_regular(Binary) of
        true -> {ok, Binary};
        false -> download(Version, Target, Directory, Report)
    end.

download(Version, Target, Directory, Report) ->
    Started = erlang:monotonic_time(millisecond),
    Base = releases_url() ++ "/v" ++ Version,
    Archive = archive_name(Version, Target),
    case fetch(Base ++ "/SHA256SUMS") of
        {ok, Sums} ->
            case checksum(Sums, Archive) of
                {ok, Expected} -> verified(Version, Target, Directory, Report, Started, Base, Archive, Expected);
                error -> failure("midgard ~ts's SHA256SUMS doesn't list ~ts", [Version, Archive])
            end;
        {error, not_found} ->
            failure("midgard ~ts isn't released (~ts/SHA256SUMS is missing)", [Version, Base]);
        {error, Reason} ->
            failure("can't download midgard ~ts: ~ts", [Version, Reason])
    end.

verified(Version, Target, Directory, Report, Started, Base, Archive, Expected) ->
    case fetch(Base ++ "/" ++ Archive) of
        {ok, Bytes} ->
            case hex(crypto:hash(sha256, Bytes)) of
                Expected ->
                    case install(Version, Bytes, Directory) of
                        {ok, Binary} ->
                            Elapsed = (erlang:monotonic_time(millisecond) - Started) / 1000,
                            Report(io_lib:format("✓ midgard ~ts (~ts) ~ts ~.1fs", [Version, Target, human_size(byte_size(Bytes)), Elapsed])),
                            {ok, Binary};
                        {error, _} = Error ->
                            Error
                    end;
                Actual ->
                    failure(
                        "~ts doesn't match midgard ~ts's SHA256SUMS (expected ~ts, got ~ts); nothing was installed",
                        [Archive, Version, Expected, Actual])
            end;
        {error, Reason} ->
            failure("can't download ~ts: ~ts", [Archive, Reason])
    end.

%% Unpacks into a directory of its own, checks the binary runs and is the
%% version it should be, then renames the directory into place. Two tasks
%% downloading at once each stage their own copy; the first rename wins and
%% the other uses it.
install(Version, Bytes, Directory) ->
    Staged = Directory ++ ".tmp-" ++ integer_to_list(erlang:unique_integer([positive])) ++ "-" ++ os:getpid(),
    Binary = filename:join(Staged, executable()),
    Installed = filename:join(Directory, executable()),
    Outcome = case unpack(Bytes, Staged) of
        ok ->
            _ = file:change_mode(Binary, 8#755),
            case version(Binary) of
                {ok, Version} ->
                    case file:rename(Staged, Directory) of
                        ok -> {ok, Installed};
                        {error, _} = Failed ->
                            case filelib:is_regular(Installed) of
                                true -> {ok, Installed};
                                false -> failure("can't install midgard into ~ts: ~tp", [Directory, Failed])
                            end
                    end;
                {ok, Other} ->
                    failure("the midgard ~ts download says it is ~ts; nothing was installed", [Version, Other]);
                {error, Output} ->
                    failure("the midgard ~ts download doesn't run here; nothing was installed:~n~ts", [Version, Output])
            end;
        {error, Reason} ->
            failure("can't unpack midgard ~ts: ~tp", [Version, Reason])
    end,
    _ = file:del_dir_r(Staged),
    Outcome.

unpack(Bytes, Staged) ->
    ok = filelib:ensure_dir(filename:join(Staged, "midgard")),
    Unpacked = case executable() of
        "midgard.exe" -> zip:extract(Bytes, [{cwd, Staged}]);
        _ -> erl_tar:extract({binary, Bytes}, [compressed, {cwd, Staged}])
    end,
    case {Unpacked, filelib:is_regular(filename:join(Staged, executable()))} of
        {{error, _} = Error, _} -> Error;
        {_, true} -> ok;
        {_, false} -> {error, {missing, executable()}}
    end.

%% What `midgard --version` says: "midgard 0.6.0" is {ok, "0.6.0"}.
version(Binary) ->
    Port = open_port({spawn_executable, Binary}, [binary, exit_status, use_stdio, stderr_to_stdout, hide, {args, ["--version"]}]),
    case collect(Port, []) of
        {0, Output} ->
            case string:lexemes(string:trim(unicode:characters_to_list(Output)), " ") of
                ["midgard", Version] -> {ok, Version};
                _ -> {error, Output}
            end;
        {_, Output} ->
            {error, Output}
    end.

collect(Port, Acc) ->
    receive
        {Port, {data, Data}} -> collect(Port, [Data | Acc]);
        {Port, {exit_status, Status}} -> {Status, iolist_to_binary(lists:reverse(Acc))}
    end.

%% Parses sha256sum's format, `HASH  NAME` per line.
-spec checksum(binary(), string()) -> {ok, string()} | error.
checksum(Sums, Name) ->
    Lines = string:split(unicode:characters_to_list(Sums), "\n", all),
    Found = [string:lowercase(Hash) || Line <- Lines,
                                       [Hash, File] <- [string:lexemes(string:trim(Line), " *")],
                                       File =:= Name, length(Hash) =:= 64],
    case Found of
        [Hash | _] -> {ok, Hash};
        [] -> error
    end.

failure(Format, Args) ->
    {error, unicode:characters_to_binary(io_lib:format(Format, Args))}.

hex(Bytes) ->
    lists:flatten([io_lib:format("~2.16.0b", [Byte]) || <<Byte>> <= Bytes]).

human_size(Bytes) when Bytes < 1000000 -> io_lib:format("~.1f kB", [Bytes / 1.0e3]);
human_size(Bytes) -> io_lib:format("~.1f MB", [Bytes / 1.0e6]).

releases_url() ->
    case os:getenv("MIDGARD_RELEASES_URL") of
        Url when is_list(Url), Url =/= "" -> string:trim(Url, trailing, "/");
        _ -> ?RELEASES
    end.

fetch(Url) ->
    ensure_http(),
    Request = {Url, [{"user-agent", "midgard-front-door"}]},
    Options = [{timeout, 120000}, {connect_timeout, 15000}, {autoredirect, true} | ssl(Url)],
    case httpc:request(get, Request, Options, [{body_format, binary}], ?PROFILE) of
        {ok, {{_, 200, _}, _, Body}} -> {ok, Body};
        {ok, {{_, 404, _}, _, _}} -> {error, not_found};
        {ok, {{_, Status, _}, _, _}} -> failure("~ts answered HTTP ~B", [Url, Status]);
        {error, Reason} -> failure("~tp", [Reason])
    end.

ssl("https://" ++ _) ->
    [{ssl, [{verify, verify_peer},
            {cacerts, public_key:cacerts_get()},
            {depth, 4},
            {customize_hostname_check, [{match_fun, public_key:pkix_verify_hostname_match_fun(https)}]}]}];
ssl(_) ->
    [].

%% A Mix archive is loaded as a plugin, so OTP's ssl and inets may not be on
%% the code path yet; rebar3 has them already.
ensure_http() ->
    lists:foreach(fun ensure_on_path/1, [crypto, asn1, public_key, ssl, inets]),
    {ok, _} = application:ensure_all_started(ssl),
    {ok, _} = application:ensure_all_started(inets),
    case inets:start(httpc, [{profile, ?PROFILE}]) of
        {ok, _} -> proxy();
        {error, {already_started, _}} -> ok
    end.

ensure_on_path(App) ->
    case code:lib_dir(App) of
        {error, bad_name} ->
            case filelib:wildcard(filename:join([code:lib_dir(), atom_to_list(App) ++ "-*", "ebin"])) of
                [Ebin | _] -> true = code:add_pathz(Ebin), ok;
                [] -> ok
            end;
        _ ->
            ok
    end.

%% HTTPS_PROXY and NO_PROXY, as curl reads them.
proxy() ->
    Get = fun(Name) ->
        case {os:getenv(Name), os:getenv(string:uppercase(Name))} of
            {Value, _} when is_list(Value), Value =/= "" -> Value;
            {_, Value} when is_list(Value), Value =/= "" -> Value;
            _ -> undefined
        end
    end,
    case Get("https_proxy") of
        undefined ->
            ok;
        Proxy ->
            case uri_string:parse(Proxy) of
                #{host := Host, port := Port} ->
                    NoProxy = case Get("no_proxy") of
                        undefined -> [];
                        List -> [string:trim(Entry) || Entry <- string:split(List, ",", all)]
                    end,
                    ok = httpc:set_options([{https_proxy, {{Host, Port}, NoProxy}}], ?PROFILE);
                _ ->
                    ok
            end
    end.

%% Runs the binary in `Directory` and returns its exit status. Its stderr
%% is this process's own, so logs reach the terminal as from a shell, colors
%% included; its stdout is copied through. Its stdin is a pipe from here,
%% which closes when this process exits however it exits, so a binary run
%% with `--exit-on-stdin-close` never outlives its front door.
-spec run(file:filename(), [string()], file:filename()) -> non_neg_integer().
run(Binary, Args, Directory) ->
    Port = open_port({spawn_executable, Binary},
                     [exit_status, use_stdio, binary, hide, {args, Args}, {cd, Directory}]),
    pass_through(Port).

pass_through(Port) ->
    receive
        {Port, {data, Data}} ->
            ok = file:write(standard_io, Data),
            pass_through(Port);
        {Port, {exit_status, Status}} ->
            Status
    end.

%% The OTP and Elixir this front door runs on, as flags, so the binary packs
%% against the same toolchain that built the project. Elixir's is left out
%% when Elixir isn't loaded, as under rebar3.
-spec toolchain() -> [string()].
toolchain() ->
    Otp = ["--otp-root", code:root_dir()],
    case code:lib_dir(elixir) of
        {error, bad_name} -> Otp;
        Lib -> Otp ++ ["--elixir-root", filename:dirname(filename:dirname(Lib))]
    end.
