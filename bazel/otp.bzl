# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Leandro Ostera <leandro@ostera.io>
"""Puts OTP's sources in a test's runfiles, under otp/ at their paths in OTP."""

def _otp_runfiles_impl(ctx):
    links = {}
    for file in ctx.files.srcs:
        if file.owner.workspace_name != "otp" and not file.owner.workspace_name.endswith("+otp"):
            fail("%s is not one of OTP's sources" % file.owner)
        path = file.owner.name if not file.owner.package else file.owner.package + "/" + file.owner.name
        links["otp/" + path] = file
    return [DefaultInfo(files = depset(ctx.files.srcs), runfiles = ctx.runfiles(symlinks = links))]

otp_runfiles = rule(
    implementation = _otp_runfiles_impl,
    doc = "Tests read these sources at runfile(\"otp/<path in OTP>\").",
    attrs = {"srcs": attr.label_list(allow_files = True, mandatory = True)},
)
