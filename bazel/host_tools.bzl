"""Local generator toolchain. No hidden PATH lookup inside build actions."""

_BUILD = '''
load("@rules_cc//cc:defs.bzl", "cc_import", "cc_library")
package(default_visibility = ["//visibility:public"])
exports_files(["perl", "nm", "bazel", "identity.txt", "otp/bin/erlc", "otp/bin/erl", "otp/bin/escript", "elixir/bin/elixir"])
filegroup(name = "otp", srcs = glob(["otp/**"]))
filegroup(name = "elixir", srcs = glob(["elixir/**"]))
'''

_ERL_FLAGS = ["+S", "1:1", "+SDcpu", "1:1", "+SDio", "1", "+A", "0"]
_REQUIREMENTS = "Install Bazel, Perl, Erlang/OTP 29 or newer, Elixir 1.21 or newer and native binutils (LLVM on Windows), then rerun Bazel"

def _otp_identity(ctx, erl):
    otp = ctx.execute([erl] + _ERL_FLAGS + ["-noshell", "-eval", 'io:format("~s~n~s",[erlang:system_info(otp_release),code:root_dir()]),halt().'])
    if otp.return_code:
        fail("Cannot locate OTP: " + otp.stderr)
    identity = otp.stdout.split("\n")
    if len(identity) != 2 or int(identity[0]) < 29:
        fail("libbeam requires Erlang/OTP 29 or newer; found " + otp.stdout)
    return identity[0], identity[1]

def _require_elixir(ctx, erl, elixir_root):
    """Elixir 1.20's Enum and URI import a bare :Dict module, which no release
    ships, so the hello_worker closure can't be complete (hello_worker_test)."""
    version = ctx.execute([erl] + _ERL_FLAGS + ["-noshell", "-pa", elixir_root + "/lib/elixir/ebin", "-eval", 'ok=application:load(elixir),{ok,V}=application:get_key(elixir,vsn),io:format("~s",[V]),halt().'])
    if version.return_code:
        fail("Cannot read the Elixir version: " + version.stderr)
    parts = version.stdout.strip().split("-")[0].split(".")
    if len(parts) < 2 or (int(parts[0]), int(parts[1])) < (1, 21):
        fail("libbeam requires Elixir 1.21 or newer (1.20's stdlib imports a nonexistent :Dict); found " + version.stdout)

def _wrapper(ctx, path, target, prefix = ""):
    """A bash launcher at a POSIX-style label: genrules run under Git's bash."""
    ctx.file(path, "#!/usr/bin/env bash\n" + prefix + 'exec "' + target + '" "$@"\n', executable = True)

def _compiler_rt_builtins(ctx, nm):
    """clang-cl doesn't link compiler-rt, which holds the 128-bit division
    helpers (__udivti3, __umodti3) that big.c's unsigned __int128 needs."""
    clang = nm.dirname.dirname.get_child("lib").get_child("clang")
    for version in sorted([entry.basename for entry in clang.readdir()], reverse = True):
        library = clang.get_child(version).get_child("lib").get_child("windows").get_child("clang_rt.builtins-x86_64.lib")
        if library.exists:
            ctx.symlink(library, "compiler_rt/clang_rt.builtins-x86_64.lib")
            return 'cc_import(name = "compiler_rt_builtins", static_library = "compiler_rt/clang_rt.builtins-x86_64.lib")\n'
    fail("Cannot find LLVM's clang_rt.builtins-x86_64.lib under " + str(clang))

def _windows(ctx):
    # Genrules run under Git for Windows' bash (BAZEL_SH). The OTP and Elixir
    # launchers are .exe and .bat files, and directory links need privileges,
    # so the repository holds bash wrappers at the same labels as on POSIX.
    perl = ctx.which("perl.exe")
    erl = ctx.which("erl.exe")
    nm = ctx.which("llvm-nm.exe")
    elixir_bat = ctx.which("elixir.bat")
    bazel = ctx.which("bazel.exe") or ctx.which("bazelisk.exe")
    if not perl or not erl or not nm or not elixir_bat or not bazel:
        fail(_REQUIREMENTS)
    otp_version, otp_root = _otp_identity(ctx, erl)
    otp_bin = otp_root + "/bin"
    for tool in ["erl", "erlc", "escript"]:
        _wrapper(ctx, "otp/bin/" + tool, otp_bin + "/" + tool + ".exe")

    # Elixir's POSIX launcher runs under Git's bash (OSTYPE=cygwin) and finds
    # erl on PATH; the .bat would reparse arguments through cmd.exe.
    elixir_root = str(elixir_bat.dirname.dirname).replace("\\", "/")
    _require_elixir(ctx, erl, elixir_root)
    _wrapper(
        ctx,
        "elixir/bin/elixir",
        elixir_root + "/bin/elixir",
        prefix = 'export PATH="$(cygpath -u "' + otp_bin + '"):$PATH"\n',
    )
    # Strawberry Perl writes CRLF through its default :crlf layer; generators
    # and their parsers expect LF, as on POSIX.
    _wrapper(ctx, "perl", str(perl).replace("\\", "/"), prefix = "export PERLIO=:unix:perlio\n")
    _wrapper(ctx, "nm", str(nm).replace("\\", "/"))
    _wrapper(ctx, "bazel", str(bazel).replace("\\", "/"))
    ctx.file("identity.txt", "OTP=" + otp_version + "\nROOT=" + otp_root + "\n")
    ctx.file("BUILD.bazel", _BUILD + _compiler_rt_builtins(ctx, nm))

def _posix(ctx):
    perl = ctx.which("perl")
    erl = ctx.which("erl")
    nm = ctx.which("nm")
    elixir = ctx.which("elixir")
    bazel = ctx.which("bazel")
    if not perl or not erl or not nm or not elixir or not bazel:
        fail(_REQUIREMENTS)
    otp_version, otp_root = _otp_identity(ctx, erl)

    # Declare the complete installed compiler/runtime tree, including compiler
    # BEAMs, rather than caching erlc outputs based only on a launcher script.
    ctx.symlink(otp_root, "otp")
    elixir_root = ctx.execute([elixir, "--erl", " ".join(_ERL_FLAGS), "-e", 'IO.write(Path.expand("../..", to_string(:code.lib_dir(:elixir))))'])
    if elixir_root.return_code:
        fail("Cannot locate Elixir: " + elixir_root.stderr)
    _require_elixir(ctx, erl, elixir_root.stdout)
    ctx.symlink(elixir_root.stdout, "elixir")
    ctx.symlink(perl, "perl")
    ctx.symlink(nm, "nm")
    ctx.symlink(bazel, "bazel")
    ctx.file("identity.txt", "OTP=" + otp_version + "\nROOT=" + otp_root + "\n")
    # GCC and Clang link their runtime helpers themselves.
    ctx.file("BUILD.bazel", _BUILD + 'cc_library(name = "compiler_rt_builtins")\n')

def _host_tools(ctx):
    if ctx.os.name.lower().startswith("windows"):
        _windows(ctx)
    else:
        _posix(ctx)

host_tools = repository_rule(implementation = _host_tools, local = True, environ = ["PATH"])
