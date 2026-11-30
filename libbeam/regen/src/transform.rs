// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! beam_transform_generated.inc: the cases of beam_makeops' transform engine
//! whose predicates and generators libbeam admits, with their helpers adapted
//! to libbeam's allocation and error handling. A case that calls anything
//! else becomes TE_UNSUPPORTED as a whole, never partially.

use crate::Result;
use crate::text::{
    lines_regex, regex_replace_all, reject_unowned_allocation, replace_all, replace_exactly_once, whole_function,
};
use regex::Regex;
use std::collections::BTreeSet;

/// Predicates copied from OTP unchanged, or with the edits in `adapt_predicate`.
const PURE_PREDICATES: [&str; 17] = [
    "distinct",
    "equal",
    "independent_moves",
    "is_offset",
    "negation_is_small",
    "never",
    "succ",
    "succ3",
    "succ4",
    "fixed_size_values",
    "floats_or_bignums",
    "mixed_types",
    "use_jump_tab",
    "is_empty_map",
    "is_small_map_literal_keys",
    "literal_is_map",
    "map_key_sort",
];
/// Predicates libbeam implements itself.
const OWNED_PREDICATES: [&str; 4] =
    ["needs_nif_padding", "is_heavy_bif", "smp_already_locked", "smp_mark_target_label"];
const TRANSFORM_GENERATORS: [&str; 21] = [
    "allocate",
    "allocate_heap",
    "init_yregs",
    "select_tuple_arity",
    "increment",
    "increment_from_minus",
    "plus_from_minus",
    "create_bin",
    "call_fun2",
    "make_fun3",
    "is_function2",
    "get",
    "element",
    "literal_timeout",
    "literal_timeout_locked",
    "select_val",
    "bs_match",
    "const_select_val",
    "jump_tab",
    "select_literals",
    "split_values",
];

pub const NOTICE: &str = "/* SPDX-License-Identifier: Apache-2.0\n \
* Copyright Ericsson AB 1996-2026. All Rights Reserved.\n \
* Native projection of complete reviewed beam_makeops cases. */\n";

fn sorted(names: &[&'static str]) -> BTreeSet<&'static str> {
    names.iter().copied().collect()
}

fn adapt_predicate(name: &str, mut body: String) -> String {
    let body_ref = &mut body;
    match name {
        "fixed_size_values" => {
            replace_all(body_ref, "beamfile_get_literal(&S->beam, Rest[i].val)", "load_literal(S, Rest[i].val)");
            replace_all(body_ref, "is_float(", "beam_transform_is_float(");
        }
        "use_jump_tab" => {
            replace_all(body_ref, "return max - min <= Size.val;", "return (Uint)max - (Uint)min <= (Uint)Size.val;");
        }
        "is_empty_map" => {
            replace_all(body_ref, "beamfile_get_literal(&S->beam, Lit.val)", "load_literal(S, Lit.val)");
            replace_all(
                body_ref,
                "is_flatmap(term) && flatmap_get_size(flatmap_val(term)) == 0",
                "beam_is_flatmap(term) && ((BeamFlatMap *)boxed_val(term))->size == 0",
            );
        }
        "is_small_map_literal_keys" => {
            replace_all(body_ref, "MAP_SMALL_MAP_LIMIT", "BEAM_FLATMAP_MAX_SIZE");
        }
        "literal_is_map" => {
            replace_all(body_ref, "beamfile_get_literal(&S->beam, Lit.val)", "load_literal(S, Lit.val)");
            replace_all(body_ref, "is_map(term)", "beam_is_flatmap(term)");
        }
        "map_key_sort" => {
            replace_all(
                body_ref,
                "beam_load_map_key_sort(S, Size, Rest)",
                "beam_transform_map_key_sort(S, Size, Rest)",
            );
        }
        _ => {}
    }
    body
}

fn adapt_create_bin(body: &mut String) -> Result<()> {
    replace_exactly_once(body, "ASSERT(src[0].type = TAG_a);", "ASSERT(src[0].type == TAG_a);")?;
    replace_exactly_once(
        body,
        "op->a = erts_alloc(ERTS_ALC_T_LOADER_TMP, op->arity * sizeof(BeamOpArg));",
        "op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));\n  if (!op->a) return NULL;",
    )?;
    replace_exactly_once(body, "beamfile_get_literal(&S->beam, Flags.val)", "load_literal(S, Flags.val)")?;
    regex_replace_all(body, r"\bBSC_(\w+)", "BEAM_BSC_${1}");
    Ok(())
}

fn adapt_make_fun(body: &mut String) -> Result<()> {
    replace_exactly_once(body, "S->beam.lambdas.count", "S->program->lambda_count")?;
    replace_exactly_once(body, "S->beam.lambdas.entries", "S->program->lambdas")?;
    replace_exactly_once(
        body,
        "beamfile_add_literal(&S->beam, make_fun((Eterm*)funp), 0)",
        "load_fun_literal(S, (size_t)Idx.val, make_fun((Eterm*)funp))",
    )?;
    replace_exactly_once(
        body,
        "erts_alloc(ERTS_ALC_T_LOADER_TMP, op->arity * sizeof(BeamOpArg))",
        "beam_palloc(S->program, op->arity, sizeof(BeamOpArg))",
    )?;
    replace_all(
        body,
        "op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));",
        "op->a = beam_palloc(S->program, op->arity, sizeof(BeamOpArg));\n  if (!op->a) return NULL;",
    );
    Ok(())
}

fn adapt_select_val(body: &mut String) {
    replace_all(
        body,
        "int arity = Size.val + 3;",
        "int arity;\n  /* Unicode-security tables are larger than the X-register file. */\n  \
         if (Size.type!=TAG_u || Size.val<2 || Size.val%2 || Size.val>65536) { S->program->error.status=BEAM_BEAM_LIMIT; return NULL; }\n  \
         arity = Size.val + 3;",
    );
    replace_all(
        body,
        "erts_alloc(ERTS_ALC_T_LOADER_TMP, op->arity * sizeof(BeamOpArg))",
        "beam_palloc(S->program, op->arity, sizeof(BeamOpArg))",
    );
    replace_all(body, "op->a[0] = Src;", "if (!op->a) return NULL;\n    op->a[0] = Src;");
    replace_all(
        body,
        "(BeamOpArg *) erts_alloc(ERTS_ALC_T_LOADER_TMP, sizeof(BeamOpArg)*(arity-2*align))",
        "beam_palloc(S->program, arity-2*align, sizeof(BeamOpArg))",
    );
    replace_all(
        body,
        "  for (i = 3; i < arity - 2*align; i++)",
        "  if (!tmp) return NULL;\n  for (i = 3; i < arity - 2*align; i++)",
    );
    replace_all(body, "erts_free(ERTS_ALC_T_LOADER_TMP, (void *) tmp);", "/* Owned temporary preparation arena. */");
}

fn adapt_select_tuple(body: &mut String) {
    replace_all(
        body,
        "erts_alloc(ERTS_ALC_T_LOADER_TMP, op->arity * sizeof(BeamOpArg))",
        "beam_palloc(S->program, op->arity, sizeof(BeamOpArg))",
    );
    replace_all(body, "op->next = NULL;\n    op->a[0]", "if (!op->a) return NULL;\n    op->next = NULL;\n    op->a[0]");
    replace_all(body, "op->next = NULL;\n  op->a[0]", "if (!op->a) return NULL;\n  op->next = NULL;\n  op->a[0]");
    replace_all(
        body,
        "erts_alloc(ERTS_ALC_T_LOADER_TMP, sizeof(BeamOpArg)*(arity-2*align))",
        "beam_palloc(S->program, arity-2*align, sizeof(BeamOpArg))",
    );
    replace_all(
        body,
        "  for (i = 3; i < arity - 2*align; i+=2)",
        "  if (!tmp) return NULL;\n  for (i = 3; i < arity - 2*align; i+=2)",
    );
    replace_all(
        body,
        "erts_free(ERTS_ALC_T_LOADER_TMP, (void *) tmp);",
        "/* Temporary argument arrays belong to the preparation arena. */",
    );
}

pub fn adapt_transform_generator(name: &str, mut body: String) -> Result<String> {
    regex_replace_all(
        &mut body,
        r"(\w+) = beamopallocator_new_op\(&\(S\)->op_allocator\);",
        "${1} = beam_load_new_op(S);\n  if (!${1}) return NULL;",
    );
    let b = &mut body;
    match name {
        "create_bin" => adapt_create_bin(b)?,
        "get" => replace_exactly_once(
            b,
            "op->a[1].val = (BeamInstr) erts_pd_make_hx(key_term);",
            "if (!dictionary_hash(S,key_term,&op->a[1].val)) return NULL;",
        )?,
        "is_function2" => replace_exactly_once(b, "if (Arity.val > MAX_ARG)", "if ((Uint)Arity.val > MAX_ARG)")?,
        "make_fun3" => adapt_make_fun(b)?,
        "const_select_val" | "jump_tab" | "select_literals" | "split_values" => {
            replace_all(b, "beamfile_get_literal(&S->beam, Src.val)", "load_literal(S, Src.val)");
            replace_all(b, "beamfile_get_literal(&S->beam, Rest[i].val)", "load_literal(S, Rest[i].val)");
            replace_all(b, "eq(term, expr)", "beam_load_literal_equal(S,term,expr)");
            replace_all(b, "beam_load_new_label(S)", "beam_transform_new_label(S)");
            regex_replace_all(
                b,
                r"(op(?:1|2)?->a) = erts_alloc\(ERTS_ALC_T_LOADER_TMP, ([^;]+)\);",
                "${1} = beam_palloc(S->program, 1, ${2});\n  if (!${1}) return NULL;",
            );
        }
        "bs_match" => {
            replace_all(b, "beamfile_get_literal(&S->beam, Flags.val)", "load_literal(S, Flags.val)");
            replace_all(b, "erts_extracted_bitstring_size(size)", "beam_match_extracted_words(size)");
            let fatal = Regex::new(
                r#"erts_exit\(ERTS_ERROR_EXIT, "loading bs_match in %T:%T/%d: no instructions loaded",\s*S->module, S->function, S->arity\);"#,
            )
            .expect("valid");
            if fatal.find_iter(b).count() != 1 {
                bail!("changed bs_match fatal boundary");
            }
            *b = fatal.replace_all(b, "S->program->error.status=BEAM_BEAM_BAD_FORMAT; return NULL;").into_owned();
        }
        "select_val" => adapt_select_val(b),
        "select_tuple_arity" => adapt_select_tuple(b),
        _ => {}
    }
    reject_unowned_allocation(&body)?;
    Ok(body)
}

pub fn adapt_transform_engine(result: &mut String) -> Result<()> {
    replace_all(
        result,
        "BeamOp* new_instr = beamopallocator_new_op(&st->op_allocator);",
        "BeamOp* new_instr = beam_load_new_op(st);\n      if (!new_instr) return TE_NO_MEMORY;",
    );
    replace_all(result, "beamopallocator_free_op(&st->op_allocator, first);", "beam_load_free_op(st, first);");
    let names = sorted(&TRANSFORM_GENERATORS).into_iter().collect::<Vec<_>>().join("|");
    regex_replace_all(
        result,
        &format!(r"(BeamOp\* new_instr = (?:{names})\([^;\n]*\);)"),
        "${1}\n      if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;",
    );
    regex_replace_all(
        result,
        r"erts_alloc\(ERTS_ALC_T_LOADER_TMP,\s*instr->arity \* sizeof\(BeamOpArg\)\)",
        "beam_palloc(st->program, instr->arity, sizeof(BeamOpArg))",
    );
    replace_all(
        result,
        "instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));",
        "instr->a = beam_palloc(st->program, instr->arity, sizeof(BeamOpArg));\n    if (!instr->a) return TE_NO_MEMORY;",
    );
    replace_all(result, "sys_memcpy", "memcpy");
    replace_all(result, "ASSERT(", "TR_REQUIRE(");
    replace_all(result, "BifEntry *entry = st->bif_imports[i];", "const BifEntry *entry = st->bif_imports[i];");
    regex_replace_all(
        result,
        r"int i = (instr->a\[\d+\])\.val;",
        "Uint i; TR_REQUIRE(${1}.type == TAG_u && ${1}.val >= 0); i = (Uint)${1}.val;",
    );
    reject_unowned_allocation(result)
}

/// `text` is the beam_opcodes.c beam_makeops writes; the result follows `NOTICE`.
pub fn project(text: &str) -> Result<String> {
    let Some(begin) = text.find("int erts_transform_engine(") else {
        bail!("missing upstream transform engine boundary");
    };
    let Some(length) = text[begin..].find("const GenOpEntry gen_opc[]") else {
        bail!("missing upstream transform engine boundary");
    };
    let engine = &text[begin..begin + length];
    let Some(finish) = engine.rfind("    default: ASSERT(0); return TE_FAIL;") else {
        bail!("missing transform default boundary");
    };
    let starts: Vec<usize> =
        lines_regex(r"^    case (\d+): /\* ([^\n]+) \*/").find_iter(engine).map(|m| m.start()).collect();
    match starts.last() {
        Some(&last) if last < finish => {}
        _ => bail!("missing transform cases"),
    }

    let pure = sorted(&PURE_PREDICATES);
    let owned = sorted(&OWNED_PREDICATES);
    let generators = sorted(&TRANSFORM_GENERATORS);
    let dependency = Regex::new(r"Call (?:predicate|generator) (\w+)").expect("valid");

    let mut result = engine[..starts[0]].to_string();
    replace_exactly_once(&mut result, "int erts_transform_engine(", "static int beam_transform_engine(")?;
    let mut used = BTreeSet::new();
    for (i, &start) in starts.iter().enumerate() {
        let next = starts.get(i + 1).copied().unwrap_or(finish);
        let body = &engine[start..next];
        let dependencies: Vec<&str> =
            dependency.captures_iter(body).map(|c| c.get(1).expect("group").as_str()).collect();
        let missing =
            dependencies.iter().any(|name| !pure.contains(name) && !owned.contains(name) && !generators.contains(name));
        if i > 0 {
            result.push('\n');
        }
        if missing {
            let header = body.split('\n').next().unwrap_or(body);
            result.push_str(header);
            result.push_str("\n      return TE_UNSUPPORTED;\n");
        } else {
            result.push_str(body);
            used.extend(dependencies);
        }
    }
    result.push_str("    default: return TE_UNSUPPORTED;\n  }\n}\n");
    adapt_transform_engine(&mut result)?;

    let mut helpers = Vec::new();
    for name in pure.iter().filter(|name| used.contains(*name)) {
        helpers.push(adapt_predicate(name, whole_function(text, &format!("static int {name}("))?));
    }
    for name in generators.iter().filter(|name| used.contains(*name)) {
        helpers.push(adapt_transform_generator(name, whole_function(text, &format!("static BeamOp* {name}("))?)?);
    }
    Ok(format!("{}\n{result}", helpers.join("\n")))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn engine(body: &str) -> String {
        format!(
            "int erts_transform_engine(LoaderState* st) {{\n  switch (opcode) {{\n{body}    \
             default: ASSERT(0); return TE_FAIL;\n  }}\n}}\nconst GenOpEntry gen_opc[] = {{}};\n"
        )
    }

    #[test]
    fn an_unknown_dependency_refuses_the_whole_case() {
        let result = project(&engine(
            "    case 1: /* unsafe */\n      /* Call predicate not_admitted */\n      forbidden_effect();\n      return TE_OK;\n",
        ))
        .unwrap();
        assert!(result.contains("    case 1: /* unsafe */\n      return TE_UNSUPPORTED;"));
        assert!(!result.contains("forbidden_effect"));
        assert!(!result.contains("return TE_FAIL"));
        assert!(result.contains("default: return TE_UNSUPPORTED;"));
    }

    #[test]
    fn admitted_cases_and_complete_predicate_bodies_are_kept() {
        let helper = "static int never(void) {\n    return 0;\n}";
        let result = project(&format!(
            "{helper}\n{}",
            engine("    case 2: /* safe */\n      /* Call predicate never */\n      if (never()) return TE_FAIL;\n      return TE_OK;\n")
        ))
        .unwrap();
        assert!(result.contains(helper));
        assert!(result.contains("if (never()) return TE_FAIL;\n      return TE_OK;"));
    }

    #[test]
    fn missing_structure_and_helpers_are_errors() {
        assert!(project("").is_err());
        assert!(project(&engine("")).is_err());
        assert!(
            project(&engine("    case 2: /* safe */\n      /* Call predicate never */\n      return TE_OK;\n"))
                .is_err()
        );
    }

    #[test]
    fn allocations_and_generator_errors_stay_fallible() {
        let mut body = "BeamOp* new_instr = beamopallocator_new_op(&st->op_allocator);\n\
                        BeamOp* new_instr = allocate(st, instr);\n\
                        beamopallocator_free_op(&st->op_allocator, first);\n\
                        instr->a = erts_alloc(ERTS_ALC_T_LOADER_TMP, instr->arity * sizeof(BeamOpArg));\n"
            .to_string();
        adapt_transform_engine(&mut body).unwrap();
        assert!(body.contains("if (!new_instr) return TE_NO_MEMORY;"));
        assert!(body.contains("if (st->program->error.status != BEAM_BEAM_OK) return TE_NO_MEMORY;"));
        assert!(body.contains("if (!instr->a) return TE_NO_MEMORY;"));
        assert!(body.contains("beam_load_free_op(st, first)"));
        assert!(!body.contains("erts_alloc"));
        assert!(adapt_transform_generator("allocate", "erts_alloc(NEW_KIND, 1);".into()).is_err());
    }

    #[test]
    fn the_import_index_is_checked_before_narrowing() {
        let mut body = "int i = instr->a[2].val;\nBifEntry *entry = st->bif_imports[i];\n".to_string();
        adapt_transform_engine(&mut body).unwrap();
        assert!(body.contains(
            "Uint i; TR_REQUIRE(instr->a[2].type == TAG_u && instr->a[2].val >= 0); i = (Uint)instr->a[2].val;"
        ));
        assert!(body.contains("const BifEntry *entry"));
    }

    #[test]
    fn reviewed_special_boundaries_cannot_silently_disappear() {
        for name in ["get", "create_bin", "make_fun3", "bs_match"] {
            assert!(adapt_transform_generator(name, "changed()".into()).is_err(), "{name}");
        }
    }
}
