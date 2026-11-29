// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! The external programs regen runs: perl for OTP's table generators, and
//! erl, escript and curl.

use crate::{Error, Result};
use std::process::{Command, Output};

/// Runs `command` to completion; a failure carries everything it printed.
pub fn run(command: &mut Command, what: &str) -> Result<Output> {
    // Compiler options from the environment would change what erlc writes.
    command.env_remove("ERL_COMPILER_OPTIONS");
    let output = command.output().map_err(|e| Error(format!("cannot run {what}: {e}")))?;
    if !output.status.success() {
        return Err(Error(format!(
            "{what} failed ({}):\n{}{}",
            output.status,
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr),
        )));
    }
    Ok(output)
}
