// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Reference headers for the representation probes: OTP's own declarations of
//! the term, binary, map and exception layouts, copied verbatim from the pinned
//! headers, so the probes can compare libbeam's layouts against OTP's.

use crate::Result;
use regex::Regex;
use std::collections::BTreeMap;

pub struct Definition {
    pub text: String,
    pub function_like: bool,
}

/// Every `#define` in a header, by name, in order, with its continuation lines.
/// This selects declarations; it is not a C preprocessor.
pub type Definitions = BTreeMap<String, Vec<Definition>>;

#[derive(Clone, Copy)]
pub enum Branch {
    First,
    Last,
}

pub fn definitions(source: &str) -> Result<Definitions> {
    let directive = Regex::new(r"^\s*#\s*define\s+(\w+)").expect("valid");
    let mut result = Definitions::new();
    let mut lines = source_lines(source);
    while let Some(mut line) = lines.next() {
        let Some(captures) = directive.captures(line) else { continue };
        let name = captures.get(1).expect("group");
        let function_like = line[name.end()..].starts_with('(');
        let name = name.as_str().to_string();
        let mut text = format!("{line}\n");
        while line.trim_end_matches([' ', '\t', '\r']).ends_with('\\') {
            let Some(next) = lines.next() else { bail!("unterminated macro: {name}") };
            line = next;
            text.push_str(line);
            text.push('\n');
        }
        result.entry(name).or_default().push(Definition { text, function_like });
    }
    Ok(result)
}

/// Lines as std::getline reads them: a trailing newline ends the last line
/// rather than starting an empty one.
fn source_lines(source: &str) -> impl Iterator<Item = &str> {
    let source = source.strip_suffix('\n').unwrap_or(source);
    source.split('\n').filter(move |_| !source.is_empty())
}

/// The definitions of whitespace-separated `names`, in that order.
pub fn macros(input: &Definitions, names: &str, branch: Branch) -> Result<String> {
    let mut output = String::new();
    for name in names.split_whitespace() {
        let Some(found) = input.get(name) else { bail!("missing macro: {name}") };
        let chosen = match branch {
            Branch::First => found.first(),
            Branch::Last => found.last(),
        };
        output.push_str(&chosen.expect("definitions are never empty").text);
    }
    Ok(output)
}

/// The one declaration from `start` through `end`.
pub fn declaration(input: &str, start: &str, end: &str) -> Result<String> {
    let Some(first) = crate::text::exactly_one(input, start) else {
        bail!("expected one declaration: {start}");
    };
    let Some(last) = input[first + start.len()..].find(end) else {
        bail!("unterminated declaration: {start}");
    };
    let last = first + start.len() + last;
    Ok(format!("{}\n", &input[first..last + end.len()]))
}

/// The initializer values of the C array `name`, without comments.
pub fn array_values(input: &str, name: &str) -> Result<Vec<String>> {
    let array = Regex::new(&format!(r"\b{name}\[[^\]]+\]\s*=\s*\{{([\s\S]*?)\}};")).expect("valid");
    let Some(found) = array.captures(input) else { bail!("missing array: {name}") };
    let comments = Regex::new(r"/\*[\s\S]*?\*/").expect("valid");
    let body = comments.replace_all(&found[1], "");
    let values: Vec<String> = body
        .split(',')
        .map(|value| value.trim_matches([' ', '\t', '\r', '\n']))
        .filter(|value| !value.is_empty())
        .map(str::to_string)
        .collect();
    if values.is_empty() {
        bail!("empty array: {name}");
    }
    Ok(values)
}

const NOTICE: &str = "/* SPDX-License-Identifier: Apache-2.0
 * Copyright Ericsson AB 1996-2026. All Rights Reserved.
 * Copyright 2026 Leandro Ostera <leandro@ostera.io>
 * Exact declarations selected from pinned OTP for flat-64 reference probes.
 * See source manifests under libbeam/core/otp/. Not a capability grant.
 */
";

/// The pinned OTP headers, and libbeam's core/exception.h.
pub struct Inputs<'a> {
    pub term: &'a str,
    pub binary: &'a str,
    pub bits: &'a str,
    pub map: &'a str,
    pub error: &'a str,
    pub core_exception: &'a str,
}

/// The files of libbeam/generated/representation/, by name.
pub fn headers(inputs: &Inputs) -> Result<Vec<(&'static str, String)>> {
    use Branch::{First, Last};
    let term = definitions(inputs.term)?;
    let bits = definitions(inputs.bits)?;
    let maps = definitions(inputs.map)?;
    let error = definitions(inputs.error)?;
    let owned_exception = definitions(inputs.core_exception)?;
    let mut files = Vec::new();

    let mut header = format!(
        "{NOTICE}#include <stdint.h>
#include <stddef.h>
#include <assert.h>
typedef uintptr_t Eterm; typedef uintptr_t Uint; typedef intptr_t Sint;
#define SWORD_CONSTANT(x) ((Sint)(x))
#define ASSERT(x) assert(x)
#define _ET_APPLY(f,x) _unchecked_##f(x)
"
    );
    header += &macros(
        &term,
        "TAG_PTR_MASK__ TAG_LITERAL_PTR _TAG_PRIMARY_SIZE _TAG_PRIMARY_MASK TAG_PRIMARY_HEADER TAG_PRIMARY_LIST
TAG_PRIMARY_BOXED TAG_PRIMARY_IMMED1 _TAG_IMMED1_SIZE _TAG_IMMED1_MASK
_TAG_IMMED1_IMMED2 _TAG_IMMED1_SMALL _TAG_IMMED2_SIZE _TAG_IMMED2_MASK
_TAG_IMMED2_ATOM _TAG_IMMED2_NIL _TAG_HEADER_MASK _HEADER_ARITY_OFFS
__MAKE_SUBTAG ARITYVAL_SUBTAG FLOAT_SUBTAG POS_BIG_SUBTAG NEG_BIG_SUBTAG REF_SUBTAG
FUN_SUBTAG RECORD_SUBTAG HEAP_BITS_SUBTAG SUB_BITS_SUBTAG BIN_REF_SUBTAG MAP_SUBTAG
EXTERNAL_PID_SUBTAG EXTERNAL_PORT_SUBTAG EXTERNAL_REF_SUBTAG _TAG_HEADER_ARITYVAL _TAG_HEADER_FLOAT
_make_header NIL SMALL_BITS MAX_SMALL MIN_SMALL MAX_ARITYVAL make_small is_small make_atom is_atom
_unchecked_signed_val signed_val _unchecked_atom_val atom_val make_arityval
make_arityval_zero _unchecked_arityval arityval _unchecked_make_boxed make_boxed
_unchecked_ptr_val _unchecked_boxed_val boxed_val _unchecked_make_list make_list
_unchecked_list_val list_val make_tuple TUPLE2 CAR CDR CONS",
        First,
    )?;
    header += "#ifndef NDEBUG\n";
    header += &macros(&term, "THE_NON_VALUE", First)?;
    header += "#else\n";
    header += &macros(&term, "THE_NON_VALUE", Last)?;
    header += "#endif\n";
    files.push(("term_reference.h", header));

    let mut header = format!(
        "{NOTICE}#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
typedef uintptr_t Uint, UWord, Eterm; typedef intptr_t SWord;
typedef uint64_t Uint64; typedef _Atomic Uint erts_refc_t;
#define ERTS_BINARY_STRUCT_ALIGNMENT
"
    );
    header += &macros(
        &term,
        "_TAG_PRIMARY_SIZE TAG_PRIMARY_HEADER _TAG_HEADER_MASK _HEADER_ARITY_OFFS __MAKE_SUBTAG SUB_BITS_SUBTAG BIN_REF_SUBTAG _TAG_HEADER_SUB_BITS _TAG_HEADER_BIN_REF _make_header",
        First,
    )?;
    header += &declaration(inputs.binary, "enum binary_flags {", "\n};")?;
    header += &declaration(inputs.binary, "struct binary_internals {", "\n};")?;
    header += &declaration(inputs.binary, "typedef struct binary {", "\n} Binary;")?;
    header += &declaration(inputs.bits, "typedef struct erl_sub_bits {", "\n} ErlSubBits;")?;
    header += &declaration(inputs.bits, "typedef struct bin_ref {", "\n} BinRef;")?;
    header += &declaration(inputs.bits, "typedef struct erl_heap_bits {", "\n} ErlHeapBits;")?;
    header += &macros(
        &bits,
        "ERL_BIN_REF_SIZE ERL_SUB_BITS_SIZE ERL_REFC_BITS_SIZE HEADER_SUB_BITS HEADER_BIN_REF ERL_ONHEAP_BINARY_LIMIT ERL_ONHEAP_BITS_LIMIT NBYTES heap_bin_size__ heap_bits_size ERL_SUB_BITS_FLAG_MUTABLE ERL_SUB_BITS_FLAG_VOLATILE",
        First,
    )?;
    header += "typedef Binary B; typedef BinRef R; typedef ErlSubBits S;
#define REF_HEADER HEADER_BIN_REF
#define SUB_HEADER HEADER_SUB_BITS
#define WRITABLE BIN_FLAG_WRITABLE
#define ACTIVE BIN_FLAG_ACTIVE_WRITER
#define MUTABLE ERL_SUB_BITS_FLAG_MUTABLE
#define VOLATILE ERL_SUB_BITS_FLAG_VOLATILE
#define LIMIT ERL_ONHEAP_BINARY_LIMIT
#define WORDS(bits) ((bits)<=ERL_ONHEAP_BITS_LIMIT ? heap_bits_size(bits) : ERL_REFC_BITS_SIZE)
";
    files.push(("binary_reference.h", header));

    let mut header = format!("{NOTICE}#include \"term.h\"\ntypedef uint16_t Uint16;\n");
    header += &declaration(inputs.map, "typedef struct flatmap_s {", "\n} flatmap_t;")?;
    header += &macros(
        &term,
        "MAP_HEADER_TAG_SZ MAP_HEADER_ARITY_SZ MAP_HEADER_TAG_FLATMAP_HEAD _TAG_HEADER_MAP make_flatmap MAP_HEADER MAP_SZ MAP3_SZ MAP3",
        First,
    )?;
    header += &macros(&maps, "MAKE_MAP_HEADER MAP_HEADER_FLATMAP MAP_HEADER_FLATMAP_SZ", First)?;
    let kinds = "BSC_APPEND BSC_PRIVATE_APPEND BSC_BINARY BSC_BINARY_FIXED_SIZE BSC_BINARY_ALL BSC_FLOAT BSC_FLOAT_FIXED_SIZE BSC_INTEGER BSC_INTEGER_FIXED_SIZE BSC_STRING BSC_UTF8 BSC_UTF16 BSC_UTF32";
    let aliases = "K_APPEND K_PRIVATE K_BINARY K_BINARY_FIXED K_ALL K_FLOAT K_FLOAT_FIXED K_INTEGER K_INTEGER_FIXED K_STRING K_UTF8 K_UTF16 K_UTF32";
    header += &macros(&bits, kinds, First)?;
    header += "typedef flatmap_t M;\n#define WORDS MAP3_SZ\n#define BUILD MAP3\n";
    let (kinds, aliases): (Vec<&str>, Vec<&str>) =
        (kinds.split_whitespace().collect(), aliases.split_whitespace().collect());
    assert_eq!(kinds.len(), aliases.len(), "one alias per descriptor kind");
    let mut core_aliases = String::new();
    for (native, alias) in kinds.iter().zip(&aliases) {
        header += &format!("#define {alias} {native}\n");
        core_aliases += &format!("#define {alias} BEAM_{native}\n");
    }
    files.push(("flatmap_reference.h", header));
    files.push(("flatmap_core_aliases.h", format!("{NOTICE}{core_aliases}")));

    let owned: Vec<(&str, &Vec<Definition>)> = owned_exception
        .iter()
        .filter_map(|(name, variants)| name.strip_prefix("BEAM_").map(|native| (native, variants)))
        .collect();
    if owned.is_empty() {
        bail!("missing exception definitions");
    }
    let names: String = owned.iter().map(|(native, _)| format!("{native} ")).collect();
    files.push(("exception_reference.h", format!("{NOTICE}#include \"term.h\"\n{}", macros(&error, &names, First)?)));

    let mut body = String::from(
        "#include <stdio.h>
#include <inttypes.h>
#ifdef BEAM_REFERENCE
#define VALUE(name) name
#else
#define VALUE(name) BEAM_##name
#endif
int main(void) {
",
    );
    for (native, variants) in &owned {
        if !variants[0].function_like {
            body += &format!("printf(\"{native}=%\" PRIuPTR \"\\n\", (Uint)VALUE({native}));\n");
        }
    }
    body += "Uint hash=0; for(Uint code=0;code<32768;++code) {\n";
    for name in ["GET_EXC_CLASS", "GET_EXC_INDEX", "PRIMARY_EXCEPTION", "NATIVE_EXCEPTION"] {
        body += &format!("hash=hash*UINT64_C(1099511628211)+VALUE({name})(code);\n");
    }
    body += "} printf(\"fields=%\" PRIuPTR \"\\n\",hash); return 0; }\n";
    files.push(("exception_probe.inc", format!("{NOTICE}{body}")));
    Ok(files)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_original_macros_and_chooses_branches_explicitly() {
        let source = "#define VALUE 1\n#define FN(x) ((x) + \\\n  VALUE)\n#define VALUE 2\n";
        let parsed = definitions(source).unwrap();
        assert_eq!(
            macros(&parsed, "VALUE FN", Branch::First).unwrap(),
            "#define VALUE 1\n#define FN(x) ((x) + \\\n  VALUE)\n"
        );
        assert_eq!(macros(&parsed, "VALUE", Branch::Last).unwrap(), "#define VALUE 2\n");
        assert!(!parsed["VALUE"][0].function_like);
        assert!(parsed["FN"][0].function_like);
        assert!(macros(&parsed, "MISSING", Branch::First).is_err());
    }

    #[test]
    fn an_object_expression_is_not_a_function_macro() {
        assert!(!definitions("#define VALUE (1 + 2)\n").unwrap()["VALUE"][0].function_like);
    }

    #[test]
    fn an_unterminated_continuation_is_rejected() {
        assert!(definitions("#define BAD \\").is_err());
    }

    #[test]
    fn a_declaration_must_be_unique_and_complete() {
        let good = "typedef struct value {\n int member;\n} Value;";
        assert_eq!(declaration(good, "typedef struct value {", "\n} Value;").unwrap(), format!("{good}\n"));
        assert!(declaration(&good.repeat(2), "typedef struct value {", "\n} Value;").is_err());
        assert!(declaration("", "typedef struct value {", "\n} Value;").is_err());
        assert!(declaration("typedef struct value {", "typedef struct value {", "\n} Value;").is_err());
    }

    #[test]
    fn array_comments_do_not_change_values() {
        assert_eq!(
            array_values("Eterm values[2] = { first, /* , ignored */ second, };", "values").unwrap(),
            ["first", "second"]
        );
        assert!(array_values("", "values").is_err());
        assert!(array_values("Eterm values[2] = {};", "values").is_err());
    }
}
