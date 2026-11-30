// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! The BIF inventory: for each `erlang` function libbeam was asked to support
//! (libbeam/core/otp/bif-batch-request.txt), what OTP's sources say about it.
//! These are source facts only: a declaration or a candidate body is neither
//! a capability nor evidence that libbeam runs it.

use crate::{Result, sha256_hex};
use regex::Regex;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

pub const REQUEST: &str = "libbeam/core/otp/bif-batch-request.txt";

/// An `erlang` function by name and arity, as `name/arity` or `'name'/arity`.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Mfa {
    pub function: String,
    pub arity: u32,
}

impl Mfa {
    pub fn parse(text: &str) -> Result<Mfa> {
        let Some(slash) = text.rfind('/').filter(|&slash| slash > 0) else { bail!("malformed MFA: {text}") };
        if text.chars().any(char::is_whitespace) {
            bail!("malformed MFA: {text}");
        }
        let mut name = &text[..slash];
        if name.contains('\'') {
            if name.len() < 2 || !name.starts_with('\'') || !name.ends_with('\'') || name.matches('\'').count() != 2 {
                bail!("malformed quoted MFA: {text}");
            }
            name = &name[1..name.len() - 1];
        }
        let digits = &text[slash + 1..];
        let arity = match digits.parse::<u32>() {
            Ok(arity) if digits.bytes().all(|b| b.is_ascii_digit()) && arity <= 255 => arity,
            _ => bail!("invalid MFA: {text}"),
        };
        if name.is_empty() {
            bail!("invalid MFA: {text}");
        }
        Ok(Mfa { function: name.to_string(), arity })
    }
}

/// The requested functions, in order; `#` starts a comment line.
pub fn requested(text: &str) -> Result<Vec<Mfa>> {
    let mut result = Vec::new();
    let mut seen = BTreeSet::new();
    for line in text.lines() {
        let line = line.trim_matches([' ', '\t', '\r', '\n', '\x0b', '\x0c']);
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mfa = Mfa::parse(line)?;
        if !seen.insert(mfa.clone()) {
            bail!("duplicate requested MFA: {line}");
        }
        result.push(mfa);
    }
    if result.is_empty() {
        bail!("empty request inventory");
    }
    Ok(result)
}

/// Reads a file as text for scanning: OTP's C sources aren't all UTF-8.
fn read_text(path: &Path) -> Result<(String, Vec<u8>)> {
    let bytes = crate::read(path)?;
    Ok((String::from_utf8_lossy(&bytes).into_owned(), bytes))
}

fn c_files(directory: &Path, into: &mut Vec<PathBuf>) -> Result<()> {
    let entries =
        std::fs::read_dir(directory).map_err(|e| crate::Error(format!("cannot list {}: {e}", directory.display())))?;
    for entry in entries {
        let path = entry.map_err(|e| crate::Error(format!("cannot list {}: {e}", directory.display())))?.path();
        if path.is_dir() {
            c_files(&path, into)?;
        } else if path.is_file() && path.extension().is_some_and(|e| e == "c") {
            into.push(path);
        }
    }
    Ok(())
}

/// The inventory report. `otp` is OTP's source tree, `repo` this repository;
/// paths in the report are `otp/...` and repository-relative.
pub fn audit(otp: &Path, repo: &Path, request: &Path) -> Result<Value> {
    let relative = |path: &Path| -> String {
        if let Ok(inside) = path.strip_prefix(otp) {
            format!("otp/{}", inside.to_string_lossy().replace('\\', "/"))
        } else {
            path.strip_prefix(repo).unwrap_or(path).to_string_lossy().replace('\\', "/")
        }
    };

    let table_path = otp.join("erts/emulator/beam/bif.tab");
    let declaration = Regex::new(r"^(bif|ubif|hbif)\s+erlang:(\S+)/(\d+)(?:\s+(\w+))?\s*$").expect("valid");
    let starts_declaration = Regex::new(r"^(bif|ubif|hbif)\s+erlang:").expect("valid");
    let mut table: BTreeMap<Mfa, Value> = BTreeMap::new();
    for (number, line) in read_text(&table_path)?.0.lines().enumerate() {
        let Some(found) = declaration.captures(line) else {
            if starts_declaration.is_match(line) {
                bail!("unparsed erlang declaration: {line}");
            }
            continue;
        };
        let key = Mfa::parse(&format!("{}/{}", &found[2], &found[3]))?;
        let symbol = found.get(4).map_or_else(|| format!("{}_{}", key.function, &found[3]), |s| s.as_str().to_string());
        let row = json!({"kind": &found[1], "symbol": symbol, "line": number + 1});
        if table.insert(key, row).is_some() {
            bail!("duplicate native declaration: {line}");
        }
    }

    let mut paths = Vec::new();
    c_files(&otp.join("erts/emulator"), &mut paths)?;
    paths.sort();
    let definition = Regex::new(r"\b(?:BIF_RETTYPE|Eterm)\s+(\w+)\s*\(").expect("valid");
    let mut definitions: BTreeMap<String, Vec<Value>> = BTreeMap::new();
    for path in &paths {
        let (text, bytes) = read_text(path)?;
        let digest = sha256_hex(&bytes);
        for found in definition.captures_iter(&text) {
            let whole = found.get(0).expect("match");
            let line = 1 + text[..whole.start()].matches('\n').count();
            definitions.entry(found[1].to_string()).or_default().push(json!({
                "path": relative(path), "line": line, "sha256": digest,
            }));
        }
    }

    let engine_path = repo.join("libbeam/core/engine.c");
    let engine = read_text(&engine_path)?.0;
    let mut registered = engine.clone();
    let preloaded_path = otp.join("erts/preloaded/src/erlang.erl");
    let mut sources = vec![table_path.clone(), preloaded_path.clone(), engine_path, request.to_path_buf()];
    let mut predicate_symbols = BTreeSet::new();
    for file in ["capability_denials.def", "type_predicates.def"] {
        let path = repo.join("libbeam/core").join(file);
        if !path.is_file() || !engine.contains(&format!("#include \"{file}\"")) {
            continue;
        }
        let text = read_text(&path)?.0;
        sources.push(path);
        registered.push('\n');
        registered.push_str(&text);
        if file == "type_predicates.def" {
            let pattern = crate::text::lines_regex(r"^BEAM_TYPE_PREDICATE\((\w+),");
            predicate_symbols.extend(pattern.captures_iter(&text).map(|c| format!("{}_1", &c[1])));
        }
    }

    let requests = requested(&read_text(request)?.0)?;
    let preloaded = read_text(&preloaded_path)?.0;
    let mut native_count = 0;
    let mut rows = Vec::new();
    for mfa in &requests {
        let mut row = json!({
            "module": "erlang", "function": mfa.function, "arity": mfa.arity,
            "policy_status": "unreviewed", "implementation_evidence": [],
        });
        if let Some(native) = table.get(mfa) {
            native_count += 1;
            let symbol = native["symbol"].as_str().expect("symbol").to_string();
            let binding =
                Regex::new(&format!(r"(?:\{{BIF_|BEAM_DENIAL\(BIF_){}\s*,", regex::escape(&symbol))).expect("escaped");
            row["native_declaration"] = native.clone();
            row["native_source_candidates"] = Value::Array(definitions.get(&symbol).cloned().unwrap_or_default());
            row["native_id_in_engine_catalog"] =
                Value::Bool(binding.is_match(&registered) || predicate_symbols.contains(&symbol));
        } else {
            row["native_declaration"] = Value::Null;
            row["requires_wrapper_or_intrinsic_review"] = Value::Bool(true);
        }
        let plain = format!("{}(", mfa.function);
        let quoted = format!("'{}'(", mfa.function);
        let heads: Vec<usize> = preloaded
            .lines()
            .enumerate()
            .filter(|(_, line)| line.starts_with(&plain) || line.starts_with(&quoted))
            .map(|(number, _)| number + 1)
            .collect();
        row["preloaded_head_candidate_lines"] = json!(heads);
        rows.push(row);
    }

    let mut hashes = serde_json::Map::new();
    for path in &sources {
        hashes.insert(relative(path), Value::String(sha256_hex(&crate::read(path)?)));
    }
    Ok(json!({
        "scope": "source facts and proposed contracts; not capability admission or test coverage",
        "common_proposed_contract": {},
        "requested_count": rows.len(),
        "direct_native_declarations": native_count,
        "source_hashes": hashes,
        "entries": rows,
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    #[test]
    fn names_and_arities_parse_exactly() {
        let parsed = requested("# requirement list\n\n+/1\n'/'/2\nfoo/0\nfoo/255\n").unwrap();
        let expected: Vec<Mfa> = ["+/1", "'/'/2", "foo/0", "foo/255"].iter().map(|t| Mfa::parse(t).unwrap()).collect();
        assert_eq!(parsed, expected);
        assert_eq!(expected[1].function, "/");
    }

    #[test]
    fn invalid_or_duplicate_requests_fail() {
        for input in [
            "",
            "# empty\n",
            "foo/-1",
            "foo/256",
            "foo",
            "'foo/1",
            "foo'/1",
            "''/1",
            "foo/1\n'foo'/1",
            "foo/1\nfoo/1",
            "foo /1",
            "foo/+1",
            "foo/9999999999999999999999",
        ] {
            assert!(requested(input).is_err(), "{input:?}");
        }
    }

    struct Tree(tempfile::TempDir);

    impl Tree {
        fn new() -> Tree {
            let tree = Tree(tempfile::tempdir().unwrap());
            tree.put("request.txt", "+/1\ntrace_info/2\napply/2\nunknown/0\n");
            tree.put("otp/erts/emulator/beam/bif.tab", "ubif erlang:'+'/1 splus_1\nbif erlang:trace_info/2\n");
            tree.put(
                "otp/erts/emulator/beam/example.c",
                "BIF_RETTYPE splus_1(BIF_ALIST_1) { return 0; }\nEterm\ntrace_info_2(BIF_ALIST_2) { return 0; }\n",
            );
            tree.put(
                "otp/erts/preloaded/src/erlang.erl",
                "apply(Fun, Args) -> erlang:apply(Fun, Args).\napply(Module, Name, Args) -> erlang:apply(Module, Name, Args).\n",
            );
            tree.put(
                "libbeam/core/engine.c",
                "{BIF_splus_1, {am_erlang, am_Plus, 1, implementation, BIF_KIND_GUARD}}\n",
            );
            tree
        }
        fn put(&self, name: &str, text: &str) {
            let path = self.0.path().join(name);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(path, text).unwrap();
        }
        fn audit(&self) -> Result<Value> {
            let root = self.0.path();
            audit(&root.join("otp"), root, &root.join("request.txt"))
        }
    }

    #[test]
    fn candidates_claim_neither_semantics_nor_coverage() {
        let tree = Tree::new();
        let result = tree.audit().unwrap();
        assert_eq!(result["requested_count"], 4);
        assert_eq!(result["direct_native_declarations"], 2);
        let rows = &result["entries"];
        assert_eq!(rows[0]["native_declaration"]["symbol"], "splus_1");
        assert_eq!(rows[0]["native_id_in_engine_catalog"], true);
        assert_eq!(rows[1]["native_id_in_engine_catalog"], false);
        assert_eq!(rows[1]["native_source_candidates"][0]["line"], 2);
        assert!(rows[2]["native_declaration"].is_null());
        assert_eq!(rows[2]["preloaded_head_candidate_lines"], json!([1, 2]));
        assert_eq!(rows[3]["preloaded_head_candidate_lines"], json!([]));
        for row in rows.as_array().unwrap() {
            assert_eq!(row["policy_status"], "unreviewed");
            assert_eq!(row["implementation_evidence"], json!([]));
        }
        for (name, digest) in result["source_hashes"].as_object().unwrap() {
            let bytes = fs::read(tree.0.path().join(name)).unwrap();
            assert_eq!(digest, &Value::String(sha256_hex(&bytes)));
        }
        assert_eq!(tree.audit().unwrap(), result);
    }

    #[test]
    fn duplicate_native_declarations_fail() {
        let tree = Tree::new();
        tree.put("otp/erts/emulator/beam/bif.tab", "bif erlang:trace_info/2\nbif erlang:trace_info/2\n");
        assert!(tree.audit().is_err());
    }

    #[test]
    fn unparsed_native_declarations_fail() {
        let tree = Tree::new();
        tree.put("otp/erts/emulator/beam/bif.tab", "bif erlang:trace_info/2 unexpected extra\n");
        assert!(tree.audit().is_err());
    }
}
