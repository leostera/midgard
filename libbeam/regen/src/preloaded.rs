// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! The preloaded `erlang` module: the few functions of OTP's erlang.erl that
//! libbeam runs as BEAM code, copied whole, compiled by erlc and embedded as
//! bytes in beam_preloaded_generated.inc.

use crate::Result;
use crate::text::lines_regex;

/// The functions to copy, by the first line of each, which must be unique.
const STARTS: [&str; 4] = [
    "spawn(F) when erlang:is_function(F) ->",
    "spawn_monitor(F) when erlang:is_function(F, 0) ->",
    "spawn_link(F) when erlang:is_function(F, 0) ->",
    "badarg_with_info(Args) ->",
];

/// erlang.erl with only the functions in `STARTS`, each through the first
/// line that ends with a period.
pub fn extract(source: &str) -> Result<String> {
    let mut result = String::from(
        "%% SPDX-License-Identifier: Apache-2.0\n\
         %% Copyright Ericsson AB 1996-2026. All Rights Reserved.\n\
         %% Complete functions extracted without body changes.\n\
         -module(erlang).\n-compile(no_auto_import).\n\
         -export([spawn/1,spawn_monitor/1,spawn_link/1]).\n",
    );
    for (i, start) in STARTS.iter().enumerate() {
        let anchor = format!("\n{start}");
        let Some(position) = crate::text::exactly_one(source, &anchor) else {
            bail!("missing or ambiguous preloaded function: {start}");
        };
        let begin = position + 1;
        let Some(length) = source[begin..].find(".\n") else {
            bail!("unterminated preloaded function: {start}");
        };
        if i > 0 {
            result.push('\n');
        }
        result.push_str(&source[begin..begin + length + 2]);
    }
    Ok(result)
}

/// `beam` as a C array, after checking it is one complete BEAM container.
pub fn embed(beam: &[u8]) -> Result<String> {
    if beam.len() < 12 || &beam[0..4] != b"FOR1" || &beam[8..12] != b"BEAM" {
        bail!("expected ordinary compiler-produced BEAM");
    }
    let declared = u32::from_be_bytes(beam[4..8].try_into().expect("four bytes")) as usize;
    if declared != beam.len() - 8 {
        bail!("BEAM container length mismatch");
    }
    let mut result = String::from(
        "/* SPDX-License-Identifier: Apache-2.0\n \
         * Copyright Ericsson AB 1996-2026. All Rights Reserved.\n \
         * Compiler-produced BEAM; not an alternate instruction encoding. */\n\
         static const unsigned char beam_preloaded_erlang[] = {\n",
    );
    for (i, byte) in beam.iter().enumerate() {
        result.push_str(&byte.to_string());
        result.push(',');
        if i % 24 == 23 || i + 1 == beam.len() {
            result.push('\n');
        }
    }
    result.push_str("};\n");
    Ok(result)
}

/// The bytes an `embed` result holds.
#[cfg(test)]
fn embedded_bytes(source: &str) -> Result<Vec<u8>> {
    let Some(body) = source.split_once("[] = {\n").and_then(|(_, rest)| rest.split_once("};")) else {
        bail!("not an embedded BEAM");
    };
    body.0
        .split(|c: char| c == ',' || c.is_ascii_whitespace())
        .filter(|value| !value.is_empty())
        .map(|value| value.parse::<u8>().map_err(|_| crate::Error(format!("not a byte: {value}"))))
        .collect()
}

/// OTP's `erlang:convert_time_unit/3`, alone in a module, as the reference the
/// time unit tests compare libbeam's against.
pub fn pinned_time_reference(source: &str) -> Result<String> {
    let pattern = lines_regex(r"(?s)^(convert_time_unit\(Time, FromUnit, ToUnit\) ->.*?^    end\.)");
    let Some(function) = pattern.captures(source) else {
        bail!("missing pinned function convert_time_unit/3");
    };
    Ok(format!(
        "-module(pinned_time_reference).\n-export([convert_time_unit/3]).\n{}\n\
         error_with_info(Reason,Args) -> erlang:error(Reason,Args).\n",
        &function[1]
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    const SOURCE: &str = "-module(erlang).\n\
        spawn(F) when erlang:is_function(F) ->\n    retained(F);\nspawn(F) -> badarg_with_info([F]).\n\
        unselected() -> forbidden.\n\
        spawn_link(F) when erlang:is_function(F, 0) ->\n    linked_body(F);\nspawn_link(F) -> badarg_with_info([F]).\n\
        spawn_monitor(F) when erlang:is_function(F, 0) ->\n    monitor_body(F);\nspawn_monitor(F) -> badarg_with_info([F]).\n\
        badarg_with_info(Args) ->\n    erlang:error(badarg, Args, [{error_info, #{module => erl_erts_errors}}]).\n";

    #[test]
    fn keeps_all_clauses_and_the_helper_without_unselected_code() {
        let result = extract(SOURCE).unwrap();
        assert!(result.contains(
            "spawn(F) when erlang:is_function(F) ->\n    retained(F);\nspawn(F) -> badarg_with_info([F]).\n"
        ));
        assert!(result.contains(
            "spawn_monitor(F) when erlang:is_function(F, 0) ->\n    monitor_body(F);\nspawn_monitor(F) -> badarg_with_info([F]).\n"
        ));
        assert!(result.contains("erlang:error(badarg, Args, [{error_info, #{module => erl_erts_errors}}]).\n"));
        assert!(result.contains(
            "spawn_link(F) when erlang:is_function(F, 0) ->\n    linked_body(F);\nspawn_link(F) -> badarg_with_info([F]).\n"
        ));
        assert!(!result.contains("unselected"));
        assert!(result.contains("-compile(no_auto_import)."));
    }

    #[test]
    fn refuses_missing_ambiguous_and_truncated_functions() {
        assert!(extract("").is_err());
        assert!(extract(&SOURCE.repeat(2)).is_err());
        assert!(extract(&SOURCE[..SOURCE.len() - 2]).is_err());
    }

    #[test]
    fn embeds_unsigned_bytes_exactly_and_reads_them_back() {
        let beam = b"FOR1\0\0\0\x06BEAM\0\xff";
        let result = embed(beam).unwrap();
        assert!(result.contains("70,79,82,49,0,0,0,6,66,69,65,77,0,255,\n};\n"));
        assert_eq!(embed(beam).unwrap(), result);
        assert_eq!(embedded_bytes(&result).unwrap(), beam);
    }

    #[test]
    fn rejects_non_beam_and_incorrect_container_length() {
        assert!(embed(b"").is_err());
        assert!(embed(b"FOR1xxxxBEAM").is_err());
        assert!(embed(b"FOR1\0\0\0\x08BEAM").is_err());
    }

    #[test]
    fn the_committed_embedding_is_one_complete_beam() {
        let path = crate::repository().join("libbeam/generated/atoms/beam_preloaded_generated.inc");
        let source = std::fs::read_to_string(path).unwrap();
        let beam = embedded_bytes(&source).unwrap();
        assert_eq!(embed(&beam).unwrap(), source);
    }

    #[test]
    fn the_time_reference_copies_one_whole_function() {
        let source = "x() -> y.\nconvert_time_unit(Time, FromUnit, ToUnit) ->\n    case 1 of\n        _ -> ok\n    end.\nz() -> w.\n";
        let module = pinned_time_reference(source).unwrap();
        assert!(
            module.starts_with("-module(pinned_time_reference).\n-export([convert_time_unit/3]).\nconvert_time_unit(")
        );
        assert!(module.contains("        _ -> ok\n    end.\nerror_with_info("));
        assert!(!module.contains("z() -> w."));
        assert!(pinned_time_reference("x() -> y.\n").is_err());
    }
}
