// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Runs bench/scheduler/scheduler_bench.cpp, built optimised with the rest of
//! libbeam's programs, on its fixture. Arguments after `--` go to it:
//!
//! ```text
//! cargo bench -p libbeam-tests --bench scheduler -- --suites=echo --workers=1,12
//! ```

fn main() {
    // Cargo passes --bench to benchmarks that bring their own harness.
    let args: Vec<String> = std::env::args().skip(1).filter(|arg| arg != "--bench").collect();
    let fixture = libbeam_tests::source("bench/scheduler/sched_work.beam");
    // Results go to bench/results/, from the repository root.
    let status = std::process::Command::new(libbeam_tests::program("scheduler_bench"))
        .current_dir(libbeam_tests::repository())
        .arg(format!("--fixture={}", fixture.display()))
        .args(&args)
        .status()
        .unwrap_or_else(|e| panic!("cannot run scheduler_bench: {e}"));
    std::process::exit(status.code().unwrap_or(1));
}
