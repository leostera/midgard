// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! libbeam's atom and BIF tables, from what OTP's `make_tables` writes.

use crate::Result;
use crate::text::lines_regex;

pub struct Atoms {
    /// beam_atoms_generated.inc
    pub source: String,
    /// beam_atoms_generated.h
    pub header: String,
    /// beam_bif_ids_generated.h
    pub bif_ids: String,
}

/// Atoms libbeam needs beyond OTP's, appended after OTP's so that OTP's
/// indices stay what they are.
const OWNED_ATOMS: [&str; 3] = ["set_cookie", "load_module", "spawn_monitor"];

const NOTICE: &str = "/* SPDX-License-Identifier: Apache-2.0\n \
* Copyright Ericsson AB 1996-2026. All Rights Reserved.\n \
* Copyright 2026 Leandro Ostera <leandro@ostera.io>\n \
* Generated from admitted OTP naming inputs; not a BIF capability list.\n \
*/\n";

fn replace_once(text: &mut String, before: &str, after: &str) -> Result<()> {
    match crate::text::exactly_one(text, before) {
        Some(offset) => {
            text.replace_range(offset..offset + before.len(), after);
            Ok(())
        }
        None => bail!("missing or ambiguous generator declaration: {before}"),
    }
}

/// `source` and `header` are make_tables' erl_atom_table.c and .h, and
/// `bif_header` its erl_bif_table.h.
pub fn project(mut source: String, mut header: String, bif_header: &str) -> Result<Atoms> {
    replace_once(
        &mut source,
        "char* erl_atom_names[]",
        "static const char *const beam_predefined_names[]",
    )?;
    replace_once(
        &mut header,
        "extern char* erl_atom_names[];",
        "/* Names are private immutable data in atoms.c. */",
    )?;
    header = header.replace("__ERL_ATOM_TABLE_H__", "LIBBEAM_GENERATED_ATOMS_H");

    let names = lines_regex(r#"^  ".*",$"#).find_iter(&source).count();
    let mut indices: Vec<u64> = lines_regex(r"^#define am_\w+ make_atom\(([0-9]+)\)$")
        .captures_iter(&header)
        .map(|c| c[1].parse().expect("digits"))
        .collect();
    indices.sort_unstable();
    if names == 0 || indices.len() != names {
        bail!("atom names and numeric identities disagree");
    }
    if indices.iter().enumerate().any(|(i, &index)| index != i as u64) {
        bail!("atom identities must be unique and contiguous");
    }
    for (index, name) in (names..).zip(OWNED_ATOMS) {
        if header.contains(&format!("#define am_{name} ")) {
            bail!("owned atom already appears upstream: {name}");
        }
        replace_once(&mut source, "  0\n};", &format!("  \"{name}\",\n  0\n}};"))?;
        header.push_str(&format!("\n#define am_{name} make_atom({index})\n"));
    }

    let ids: Vec<&str> = lines_regex(r"^#define BIF_\w+ [0-9]+$")
        .find_iter(bif_header)
        .map(|m| m.as_str())
        .collect();
    if ids.is_empty() {
        bail!("missing BIF identities");
    }
    let mut bif_ids = NOTICE.to_string();
    for id in ids {
        bif_ids.push_str(id);
        bif_ids.push('\n');
    }
    Ok(Atoms { source: format!("{NOTICE}{source}"), header: format!("{NOTICE}{header}"), bif_ids })
}

#[cfg(test)]
mod tests {
    use super::*;

    const ATOMS: &str = "char* erl_atom_names[] = {\n  \"false\",\n  \"true\",\n  0\n};\n";
    const HEADER: &str = "#ifndef __ERL_ATOM_TABLE_H__\n#define __ERL_ATOM_TABLE_H__\n\
        extern char* erl_atom_names[];\n\
        #define am_false make_atom(0)\n#define am_true make_atom(1)\n#endif\n";
    const BIFS: &str = "#define BIF_test_1 0\nextern void forbidden_dispatch();\n#define BIF_SIZE 1\n";

    fn project_str(atoms: &str, header: &str, bifs: &str) -> Result<Atoms> {
        project(atoms.to_string(), header.to_string(), bifs)
    }

    #[test]
    fn keeps_original_indices_and_appends_only_owned_atoms() {
        let projected = project_str(ATOMS, HEADER, BIFS).unwrap();
        assert!(projected.source.contains(
            "static const char *const beam_predefined_names[] = {\n  \"false\",\n  \"true\",\n  \
             \"set_cookie\",\n  \"load_module\",\n  \"spawn_monitor\",\n  0\n};"
        ));
        assert!(projected.header.contains("#define am_false make_atom(0)\n#define am_true make_atom(1)"));
        assert!(projected.header.contains("#define am_set_cookie make_atom(2)\n"));
        assert!(projected.header.contains("#define am_load_module make_atom(3)\n"));
        assert!(projected.header.contains("#define am_spawn_monitor make_atom(4)\n"));
        assert!(!projected.header.contains("extern char*"));
        assert!(!projected.header.contains("__ERL_ATOM_TABLE_H__"));
        assert!(projected.header.contains("LIBBEAM_GENERATED_ATOMS_H"));
        assert!(!projected.bif_ids.contains("forbidden_dispatch"));
        assert!(projected.bif_ids.contains("#define BIF_test_1 0\n#define BIF_SIZE 1\n"));
    }

    #[test]
    fn rejects_duplicate_missing_and_changed_declarations() {
        assert!(project_str(&ATOMS.repeat(2), HEADER, BIFS).is_err());
        assert!(project_str("", HEADER, BIFS).is_err());
        assert!(project_str(ATOMS, "", BIFS).is_err());
        assert!(project_str(ATOMS, HEADER, "").is_err());
        assert!(project_str(&ATOMS.replace("  0\n};", "};"), HEADER, BIFS).is_err());
    }

    #[test]
    fn rejects_holes_duplicates_and_owned_name_collisions() {
        assert!(project_str(ATOMS, &HEADER.replace("make_atom(1)", "make_atom(3)"), BIFS).is_err());
        assert!(project_str(ATOMS, &HEADER.replace("make_atom(1)", "make_atom(0)"), BIFS).is_err());
        assert!(project_str(ATOMS, &HEADER.replace("am_true", "am_set_cookie"), BIFS).is_err());
    }
}
