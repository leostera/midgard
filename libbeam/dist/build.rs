// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Hands the bundle what libbeam-sys built for this profile and target.
use std::env;

fn main() {
    for name in ["INCLUDE", "LIB", "ZLIB", "COMPILER_RT"] {
        let value = env::var(format!("DEP_LIBBEAM_{name}")).unwrap_or_default();
        println!("cargo:rustc-env=LIBBEAM_DIST_{name}={value}");
    }
    let target = env::var("CARGO_CFG_TARGET_OS").unwrap();
    println!("cargo:rustc-env=LIBBEAM_DIST_TARGET_OS={target}");
}
