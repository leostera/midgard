"""`//libbeam:dist`: what a build outside Bazel needs to link libbeam (RFD0004).

The archives and system libraries come from the library's CcInfo, the same
link graph `runtime_linkage_test` pins, so `link.txt` can't drift from what
Bazel itself links.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")

def _library_name(file, windows):
    """`libcore.pic.a` -> `core`, `core.lib` -> `core`: the name a linker's -l takes."""
    name = file.basename
    for suffix in [".pic.a", ".a", ".lib"]:
        if name.endswith(suffix):
            name = name[:-len(suffix)]
            break
    if not windows and name.startswith("lib"):
        name = name[len("lib"):]
    return name

def _flag_line(flag):
    if flag.startswith("-l"):
        return "dylib=" + flag[len("-l"):]
    if flag == "-pthread":
        return "dylib=pthread"
    fail("libbeam_dist has no link.txt line for the link flag " + flag)

def _copy(ctx, source, path):
    output = ctx.actions.declare_file(ctx.label.name + "/" + path)
    ctx.actions.run_shell(
        inputs = [source],
        outputs = [output],
        command = 'cp "$1" "$2"',
        arguments = [source.path, output.path],
        mnemonic = "LibbeamDist",
        progress_message = "Copying %{input} into //libbeam:dist",
    )
    return output

def _libbeam_dist_impl(ctx):
    windows = ctx.attr.windows
    outputs = [_copy(ctx, header, "include/libbeam/" + header.basename) for header in ctx.files.headers]
    archives = []
    system = []
    seen = {}
    for item in ctx.attr.library[CcInfo].linking_context.linker_inputs.to_list():
        for library in item.libraries:
            # Rust and most hosts link position-independent executables.
            archive = library.pic_static_library or library.static_library
            if not archive or archive.path in seen:
                continue
            seen[archive.path] = True
            name = _library_name(archive, windows)
            outputs.append(_copy(ctx, archive, "lib/" + (name + ".lib" if windows else "lib" + name + ".a")))
            archives.append("static=" + name)
        for flag in item.user_link_flags:
            line = _flag_line(flag)
            if line not in system:
                system.append(line)
    if ctx.attr.cxx_runtime:
        system.append("dylib=" + ctx.attr.cxx_runtime)
    link = ctx.actions.declare_file(ctx.label.name + "/lib/link.txt")
    ctx.actions.write(link, "\n".join(archives + system) + "\n")
    outputs.append(link)
    return [DefaultInfo(files = depset(outputs))]

libbeam_dist = rule(
    implementation = _libbeam_dist_impl,
    doc = "A directory with libbeam's headers, static archives and link.txt.",
    attrs = {
        "library": attr.label(mandatory = True, providers = [CcInfo]),
        "headers": attr.label_list(allow_files = [".h", ".hpp"]),
        "windows": attr.bool(default = False),
        "cxx_runtime": attr.string(doc = "The C++ runtime library to link, if the platform needs one named."),
    },
)
