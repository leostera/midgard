// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! libbeam/generated/opcodes/, from the files OTP's `beam_makeops` writes.

use crate::{Result, sha256_hex};

/// How libbeam runs beam_makeops: the 64-bit interpreter, no JIT, no probes.
pub const MAKEOPS_FLAGS: [&str; 5] = ["-wordsize", "64", "-jit", "no", "-DUSE_VM_PROBES=0"];

/// The opcode tables beam_makeops reads, from libbeam/core/otp/opcodes/, in order.
pub const MAKEOPS_INPUTS: [&str; 16] = [
    "genop.tab",
    "predicates.tab",
    "generators.tab",
    "emu/ops.tab",
    "emu/predicates.tab",
    "emu/generators.tab",
    "emu/macros.tab",
    "emu/instrs.tab",
    "emu/arith_instrs.tab",
    "emu/bif_instrs.tab",
    "emu/bs_instrs.tab",
    "emu/float_instrs.tab",
    "emu/map_instrs.tab",
    "emu/msg_instrs.tab",
    "emu/select_instrs.tab",
    "emu/trace_instrs.tab",
];

/// What beam_makeops writes, in the order outputs.json records them.
pub const MAKEOPS_OUTPUTS: [&str; 5] = ["beam_opcodes.c", "beam_opcodes.h", "beam_hot.h", "beam_warm.h", "beam_cold.h"];

/// The tables of beam_opcodes.c libbeam compiles, each from its first line
/// through the next line that starts with `};`.
const TABLES: [&str; 3] =
    ["const char tag_to_letter[] = {", "const OpEntry opc[] = {", "const GenOpEntry gen_opc[] = {"];

pub fn tables(beam_opcodes_c: &str) -> Result<String> {
    let lines: Vec<&str> = beam_opcodes_c.lines().collect();
    let mut result = String::new();
    for start in TABLES {
        let Some(begin) = lines.iter().position(|line| line.starts_with(start)) else {
            bail!("missing opcode table: {start}");
        };
        let Some(length) = lines[begin..].iter().position(|line| line.starts_with("};")) else {
            bail!("unterminated opcode table: {start}");
        };
        for line in &lines[begin..=begin + length] {
            result.push_str(line);
            result.push('\n');
        }
    }
    Ok(result)
}

/// outputs.json: the SHA-256 of each file beam_makeops wrote, so a review sees
/// when any of them changes, even the ones libbeam doesn't compile.
pub fn digests(outputs: &[(&str, Vec<u8>)]) -> String {
    let entries: Vec<String> =
        outputs.iter().map(|(name, bytes)| format!("\"{name}\":\"{}\"", sha256_hex(bytes))).collect();
    format!("{{{}}}\n", entries.join(","))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tables_run_from_their_declaration_through_the_closing_line() {
        let source = "x\nconst char tag_to_letter[] = {\n 'a',\n};\ny\nconst OpEntry opc[] = {\n};\n\
                      const GenOpEntry gen_opc[] = {\n {0},\n};\nz\n";
        assert_eq!(
            tables(source).unwrap(),
            "const char tag_to_letter[] = {\n 'a',\n};\nconst OpEntry opc[] = {\n};\nconst GenOpEntry gen_opc[] = {\n {0},\n};\n"
        );
        assert!(tables("const char tag_to_letter[] = {\n").is_err());
    }

    #[test]
    fn digests_keep_the_order_given() {
        assert_eq!(
            digests(&[("b", b"".to_vec()), ("a", b"abc".to_vec())]),
            "{\"b\":\"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\",\
             \"a\":\"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\"}\n"
        );
    }
}
