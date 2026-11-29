// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Text surgery on OTP's sources. Every edit names the exact text it expects,
//! so a moved OTP pin fails loudly instead of generating something else.

use crate::Result;
use regex::Regex;

/// Replaces every occurrence and returns how many there were.
pub fn replace_all(text: &mut String, before: &str, after: &str) -> usize {
    assert!(!before.is_empty(), "empty replacement boundary");
    let count = text.matches(before).count();
    if count > 0 {
        *text = text.replace(before, after);
    }
    count
}

pub fn replace_exactly_once(text: &mut String, before: &str, after: &str) -> Result<()> {
    if replace_all(text, before, after) != 1 {
        bail!("changed generator boundary: {before}");
    }
    Ok(())
}

/// A pattern whose `^` and `$` match at line breaks.
pub fn lines_regex(pattern: &str) -> Regex {
    Regex::new(&format!("(?m){pattern}")).expect("generator patterns are valid")
}

pub fn regex_replace_all(text: &mut String, pattern: &str, replacement: &str) {
    *text = lines_regex(pattern).replace_all(text, replacement).into_owned();
}

/// The C function starting at `declaration`, through the first `}` that
/// starts a line. The declaration must appear exactly once.
pub fn whole_function(text: &str, declaration: &str) -> Result<String> {
    let begin = match exactly_one(text, declaration) {
        Some(begin) => begin,
        None => bail!("missing or ambiguous function: {declaration}"),
    };
    match text[begin..].find("\n}") {
        Some(end) => Ok(text[begin..begin + end + 2].to_string()),
        None => bail!("unterminated function: {declaration}"),
    }
}

/// The offset of `needle` when it occurs exactly once.
pub fn exactly_one(text: &str, needle: &str) -> Option<usize> {
    let first = text.find(needle)?;
    match text[first + needle.len()..].find(needle) {
        Some(_) => None,
        None => Some(first),
    }
}

pub fn reject_unowned_allocation(body: &str) -> Result<()> {
    for token in ["erts_alloc", "erts_free", "beamopallocator_"] {
        if body.contains(token) {
            bail!("unadapted generator allocation: {token}");
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn replacements_count_and_require_their_boundary() {
        let mut text = "a b a".to_string();
        assert_eq!(replace_all(&mut text, "a", "cc"), 2);
        assert_eq!(text, "cc b cc");
        assert!(replace_exactly_once(&mut text.clone(), "cc", "d").is_err());
        assert!(replace_exactly_once(&mut text, "b", "e").is_ok());
        assert_eq!(text, "cc e cc");
    }

    #[test]
    fn whole_functions_end_at_the_first_closing_brace_line() {
        let text = "static int f(void) {\n  if (x) {\n  }\n}\nstatic int g(void) {\n}\n";
        assert_eq!(
            whole_function(text, "static int f(").unwrap(),
            "static int f(void) {\n  if (x) {\n  }\n}"
        );
        assert!(whole_function(text, "static int h(").is_err());
        assert!(whole_function(&format!("{text}{text}"), "static int f(").is_err());
    }

    #[test]
    fn line_anchors_match_at_line_breaks() {
        let mut text = "a\nb\n".to_string();
        regex_replace_all(&mut text, "^b$", "c");
        assert_eq!(text, "a\nc\n");
    }
}
