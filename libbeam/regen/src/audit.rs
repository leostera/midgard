// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Leandro Ostera <leandro@ostera.io>
//! Checks that libbeam's copies and adaptations of OTP still start from the
//! sources they were reviewed against. Those that need OTP's tree run with
//! `regen`; those that need only this repository are also unit tests, so
//! `cargo test` catches an edited input before regen does.

use crate::inventory::{self, Mfa};
use crate::representation::array_values;
use crate::{Result, sha256_hex, tools};
use serde_json::Value;
use std::collections::BTreeMap;
use std::path::Path;
use std::process::Command;

/// OTP originals libbeam adapted, by their SHA-256 at the pinned commit.
pub const ORIGINALS: [(&str, &str); 67] = [
    ("erts/emulator/beam/beam_bif_load.c", "2eb70c13c595806337a7f4dc115a612214f7b5d9e5e7e2ba56c1d76afcd91d6d"),
    ("erts/emulator/beam/beam_common.c", "95889d02311752022b0c19bcd3d793d59c4bb28326103ca0d4c3c5dcd2e5d7c5"),
    ("erts/emulator/beam/beam_common.h", "af89a25f71e3246f492045ba8b01d9a1e0839a9ad091722044ced4af7ac9cf44"),
    ("erts/emulator/beam/beam_file.c", "52708b4a8fa136d005d962599914b095e01b7fc311c1748309d3682d4ff56d0d"),
    ("erts/emulator/beam/beam_file.h", "82a4760ac4c3b69d385a26c4c004103ca996960621d5f9bb4f62529e3b4f3718"),
    ("erts/emulator/beam/beam_load.c", "ff51d848b9817243ceb3ccd9edf245697cddbc77aaf75d076b7770461b377c19"),
    ("erts/emulator/beam/beam_transform_helpers.c", "5997b24ba2cd4c143753fb0a8617489573ba27fcfc7ecf36a5aa020e1f0c281c"),
    ("erts/emulator/beam/beam_types.c", "3f1a23fe452b3df23b15c8615ed339b6ae6daf404beb6e228da82113eb4e680f"),
    ("erts/emulator/beam/beam_types.h", "be5967d3d25980ff1b228bb2153e7dc12743aa1a96e2b9f17c1eca4cd1e6a29e"),
    ("erts/emulator/beam/bif.c", "4bb45111028b9e86edf72626dd92c8ef78397dd8906979e64a899bc5ccfd4bbb"),
    ("erts/emulator/beam/bif.tab", "5dee91bd713d8405b165a1d5f0b00cd1359c02e84ef41368d431621abe30a592"),
    ("erts/emulator/beam/big.c", "370b63b16cea64901d1974a72f049cac0954dbf52896adf737665fe2188ef7e4"),
    ("erts/emulator/beam/big.h", "07133b1fb09864bcf905f94335f5cde2600dfef644cffad99c3d1d6b6ba97f47"),
    ("erts/emulator/beam/binary.c", "381e560a653fff056a4edc78774af0f42a7c24c663231c88cbc3c5e32de12f88"),
    ("erts/emulator/beam/code_ix.h", "77b581edc92c2b625f0a85980091d31802fbc55532c31a7023922069c953c56e"),
    ("erts/emulator/beam/copy.c", "3a545dd7dc73c816a70897d07d4c353d27f7c8589938073c87da414f3d43e860"),
    ("erts/emulator/beam/dist.c", "9d28161f36c83260d9ee712a8381d7504fae51b9ab2f7b34c53e7a6195790a01"),
    ("erts/emulator/beam/emu/beam_emu.c", "af0ce4436a999e91f8479c3c04b8d8bf73df8e0e053235d8d441276da934b56e"),
    ("erts/emulator/beam/emu/bif_instrs.tab", "efa0551d5ffa27a197de60fb6759530a00a891031627b58d948442fe0f313aee"),
    ("erts/emulator/beam/emu/bs_instrs.tab", "49f203f8c900e9da964e3c483f186c7562fdb4ddb9bb2fa8a0f9af574c2d3279"),
    ("erts/emulator/beam/emu/emu_load.c", "16725d44035c5f83a17b78b1d325b96d5fa196d5c46804682d988bb733481974"),
    ("erts/emulator/beam/emu/generators.tab", "e2980f167ddb6f30a920c1bd9fe5bda682d0e73b8b744a7abfba4723e7965138"),
    ("erts/emulator/beam/emu/instrs.tab", "6191258ed0710adad9cdfd67779a8680461e695487fa5471594e1001a93d9647"),
    ("erts/emulator/beam/emu/load.h", "5a93650da38972d179e210042fef2410b7cd57a87ff69e11c24b8eb7f7ef2d5b"),
    ("erts/emulator/beam/emu/ops.tab", "d204cbdd007a51df81203211675354274b5fcabd67e8fe65e0f4badf4071e234"),
    ("erts/emulator/beam/emu/predicates.tab", "cce20c6cbb968d8d579cfe1e4f481cb51a891eb20edb71ef4681e523b0e2db0d"),
    ("erts/emulator/beam/erl_arith.c", "c4a4b1aa7c8a7c387d80df6c33b35ec50c943a309ad7e404cca0f4c53d499ef4"),
    ("erts/emulator/beam/erl_bif_guard.c", "6a254bcedaf5f57a01a8cdd6cf94f8140693be99b4735a9283d8bffa4288cc67"),
    ("erts/emulator/beam/erl_bif_info.c", "eb155df161565de32182e84e5375b66b99279dc4562602cfb60d46ada7d87f30"),
    ("erts/emulator/beam/erl_bif_op.c", "74ca827e5188657cf2726a4c8a9da6f4503675714a656041722ce10a066eead3"),
    ("erts/emulator/beam/erl_binary.h", "68a59f8e4567236b8bbc38621aac15a61ed486658cb0a754fcdc378da7d6c0db"),
    ("erts/emulator/beam/erl_bits.c", "2b803014c329c7c2c30e60c0bffda90911985b9ce1703952e7315e28694ccdb6"),
    ("erts/emulator/beam/erl_bits.h", "5a72bb9b9c14690d55ff94912faf3e8f0e9914e155593d2c6aa7474c3ff5bfec"),
    ("erts/emulator/beam/erl_fun.h", "f9d4f9322b2611443c3488f3d1f46c806e81a340bceb1a93b4aefd42613876c4"),
    ("erts/emulator/beam/erl_gc.c", "e420c7b61d0f3df557384a13357ba7b4c9e819ba242feae5a72e5141b97994b4"),
    ("erts/emulator/beam/erl_gc.h", "f1be3b3f40976409563a861e4881a7b2a1c774e6531cc3613f6304953c4fdf2d"),
    ("erts/emulator/beam/erl_map.c", "85bc8e09ec1c45855fb91838694ee14ed8daaa1a663a1a7a5a935a2cc025d698"),
    ("erts/emulator/beam/erl_map.h", "30e3e82727d9ce3031972c7d83d4b27e12f0e0997b93e778d5cd47accd9018b9"),
    ("erts/emulator/beam/erl_md5.c", "c653a4e51ad97c4dd8371379ef973efc1df3bbb53034deffb3037b5ecbbab80c"),
    ("erts/emulator/beam/erl_md5.h", "0e3f2815eccab3bc037086fa3e222a2aa4f6d33399391d3915236537b5ea2afa"),
    ("erts/emulator/beam/erl_message.c", "b35e3f0a62dcd86e02f2249d917c801f8c16dc8d35f810c46581212e7d9bab49"),
    ("erts/emulator/beam/erl_message.h", "ce7b97ef8dcb560430ee5e2a0f5886b34ac62d51444c0d22a2ecef194329bdfd"),
    ("erts/emulator/beam/erl_monitor_link.c", "69db809909d9a2063aa6e4c0cd2204efce0ff04fcea0cc53c7c301b933efbe7e"),
    ("erts/emulator/beam/erl_monitor_link.h", "62f04c707eed5d134b656bb85a6ccbe3c5d7906cfad850522a6bd85ca510dc67"),
    ("erts/emulator/beam/erl_node_tables.c", "fa200fde36b86d52ffa9b09208a701b524094f3475768f7a304c8249800bdc50"),
    ("erts/emulator/beam/erl_proc_sig_queue.c", "8c09013466104034a847e3439df4d31c4d5184d2c46430a3cdb0f86710f2c519"),
    ("erts/emulator/beam/erl_proc_sig_queue.h", "ca6c71cbfd860260cd218f2443d176000ff216bc0f8941ace4a7f3debb485168"),
    ("erts/emulator/beam/erl_process.h", "578f07bbee67870d453714e595354c3e4e0581d426501a6673e61a596e3de957"),
    ("erts/emulator/beam/erl_process_dict.c", "61324ec7c9ec188750dfd310b8da101ed7f93b49cf9fff41a202fd446a120e47"),
    ("erts/emulator/beam/erl_process_dict.h", "a27ab41585833b5e54a52734c21402274ce0ddfa6b96472be1a6cb4e5121aca8"),
    ("erts/emulator/beam/erl_ptab.c", "08743809f78709c07810a678cad30808927b03215c4e2c12ffd4d4b43532629f"),
    ("erts/emulator/beam/erl_ptab.h", "a90826c7e6f32c8c7785b6013cf3771b871e07af0aecc35a3b7cb278465a7a09"),
    ("erts/emulator/beam/erl_record.h", "5182d4032ccbdec489d71da6ea3bc4a0afdf6c5510f3f33c7f8050ced0afb5d8"),
    ("erts/emulator/beam/erl_term.h", "8e016126fb7a1bc1db8d31111601c0bea21d72207211bf91e1f3c127e943b5c2"),
    ("erts/emulator/beam/erl_utils.h", "dad589935f12dacf7004f68588417df30e041b34499a8dc1e6336a0a292e78c4"),
    ("erts/emulator/beam/erl_vm.h", "5fc1308a52c46629307cbe0fa085ca561ba1244b0252de1a59b1a35c53d8d02b"),
    ("erts/emulator/beam/error.h", "2d2c9fe1e0ab30ecd577675be575283a32ed0fc16d5342bf7faaf4fcc0d0c9a3"),
    ("erts/emulator/beam/export.h", "e428ca2f675bfcf121d6300cd91f29a48d1f71deff50a876100b3edb854a9dbf"),
    ("erts/emulator/beam/external.c", "cbfdfcef0f756c468c6f2fc8a23d478a01daeddb3a4db8e240a8590252a4414b"),
    ("erts/emulator/beam/global.h", "328b67831da9a9036eadb79fb8774fb2f67c360ac968d5b5d8740f6d703e081f"),
    ("erts/emulator/beam/hash.h", "9d4523310ac9362320b463cc48cefe28e6f5a46acdacd80229352a8252afbe22"),
    ("erts/emulator/beam/jit/arm/instr_bs.cpp", "efad1d342eab262ee33edbfefb3a9192199ca16d9cb44194c12b68a29558c792"),
    ("erts/emulator/beam/register.c", "604ba0db2a1d0d4063671368738fa8a6d409333f596bf8385e30ce419b376ad9"),
    ("erts/emulator/beam/utils.c", "d899860f79adae3cf1c52a9e644aad3c58bfe5a2242ee9fd61163ae0bed9800f"),
    ("erts/emulator/sys/unix/erl_unix_sys.h", "1d536b01ca03d79bc77ec2b9a8a63f9ea6b9bef5a7c797c9c26796a60e166758"),
    ("erts/preloaded/src/erlang.erl", "96651f6f0663d626dfabae4b4a34abce65aefcbb06e99a6867e3ce7e53ab3a1b"),
    ("lib/compiler/src/beam_validator.erl", "f77ffad2e94636df6475ff7f3651f521cc349ab1c5156523cb69571a313fa5a3"),
];

/// The opcode tables: OTP's original, libbeam's admitted copy, the original's
/// SHA-256, and the copy's when libbeam's profile changed it.
pub const OPCODE_INPUTS: [(&str, &str, &str, Option<&str>); 16] = [
    (
        "lib/compiler/src/genop.tab",
        "libbeam/core/otp/opcodes/genop.tab",
        "0f999b3797672f28bfbd4007245a95637bd38b68ac67dcfcb95eacce29e0780e",
        None,
    ),
    (
        "erts/emulator/beam/predicates.tab",
        "libbeam/core/otp/opcodes/predicates.tab",
        "6aa371b05724f1c762093d8555ed64b2711f98143571c9455b81fa7c578183f2",
        None,
    ),
    (
        "erts/emulator/beam/generators.tab",
        "libbeam/core/otp/opcodes/generators.tab",
        "cddd948034d8cf1d07b59c34885d4766cd7d929aae79ebb776909ec1b735758a",
        None,
    ),
    (
        "erts/emulator/beam/emu/ops.tab",
        "libbeam/core/otp/opcodes/emu/ops.tab",
        "d204cbdd007a51df81203211675354274b5fcabd67e8fe65e0f4badf4071e234",
        Some("9a44048355fe9586eb3111453c32f12aa9bff68835b8a6c0a9ea76ec786ca46d"),
    ),
    (
        "erts/emulator/beam/emu/predicates.tab",
        "libbeam/core/otp/opcodes/emu/predicates.tab",
        "cce20c6cbb968d8d579cfe1e4f481cb51a891eb20edb71ef4681e523b0e2db0d",
        Some("7d66baddcb010a13daa1515e74c417d9019b7a8a54121033a93ebc3ba07cafd1"),
    ),
    (
        "erts/emulator/beam/emu/generators.tab",
        "libbeam/core/otp/opcodes/emu/generators.tab",
        "e2980f167ddb6f30a920c1bd9fe5bda682d0e73b8b744a7abfba4723e7965138",
        Some("bbcbf91aaed1c54f0ba2dfb08636482c27c5f13dfa1d585a8b1dce81d3fc3155"),
    ),
    (
        "erts/emulator/beam/emu/macros.tab",
        "libbeam/core/otp/opcodes/emu/macros.tab",
        "7cdce7719cde9115a88c8a4dd0299d4dbda31be2fb40c6eea5f045d293d212c4",
        None,
    ),
    (
        "erts/emulator/beam/emu/instrs.tab",
        "libbeam/core/otp/opcodes/emu/instrs.tab",
        "6191258ed0710adad9cdfd67779a8680461e695487fa5471594e1001a93d9647",
        Some("aefa41989ca5b12c0d1040767738046f5a91f5d5fbb25ab7cea20c9a797b2020"),
    ),
    (
        "erts/emulator/beam/emu/arith_instrs.tab",
        "libbeam/core/otp/opcodes/emu/arith_instrs.tab",
        "cd590350432e121b374141c9a8df73b6862e5ec5c8a291701643018606b2f5b2",
        None,
    ),
    (
        "erts/emulator/beam/emu/bif_instrs.tab",
        "libbeam/core/otp/opcodes/emu/bif_instrs.tab",
        "efa0551d5ffa27a197de60fb6759530a00a891031627b58d948442fe0f313aee",
        None,
    ),
    (
        "erts/emulator/beam/emu/bs_instrs.tab",
        "libbeam/core/otp/opcodes/emu/bs_instrs.tab",
        "49f203f8c900e9da964e3c483f186c7562fdb4ddb9bb2fa8a0f9af574c2d3279",
        None,
    ),
    (
        "erts/emulator/beam/emu/float_instrs.tab",
        "libbeam/core/otp/opcodes/emu/float_instrs.tab",
        "47ce63c83e9a870583e350571e055bb804842c274a78af6ca09c1ce926d7a085",
        None,
    ),
    (
        "erts/emulator/beam/emu/map_instrs.tab",
        "libbeam/core/otp/opcodes/emu/map_instrs.tab",
        "7caa5a8ef0f03b4be7f1a9c9ea6a5d461abe615f4c94bebf7da53acedff56684",
        None,
    ),
    (
        "erts/emulator/beam/emu/msg_instrs.tab",
        "libbeam/core/otp/opcodes/emu/msg_instrs.tab",
        "3ff33000c76eb4598340289478f65a62538b9f9a0adb1deb2321d3c8d6d46ac4",
        None,
    ),
    (
        "erts/emulator/beam/emu/select_instrs.tab",
        "libbeam/core/otp/opcodes/emu/select_instrs.tab",
        "dbc20d1ea53a7c5f87931c5ee0f283738489c5220e79d2472cf84368f3295bd4",
        None,
    ),
    (
        "erts/emulator/beam/emu/trace_instrs.tab",
        "libbeam/core/otp/opcodes/emu/trace_instrs.tab",
        "fa49760f1c1e8d3ff68eb83127a2d02df1d6d8210cdc27ba822e67ac7106d9fb",
        None,
    ),
];

/// The committed inputs of OTP's generators, by their reviewed SHA-256.
pub const GENERATOR_INPUTS: [(&str, &str); 4] = [
    ("libbeam/tools/otp/make_tables", "4503d68bd345492db8127aad8c3ce584319a8355e3e1dafbbed2b680eb20d953"),
    ("libbeam/core/otp/atom.names", "5398fdc324c31ef664c7db603b9a6265258266582d34c3009c09f49a2e2a3ade"),
    ("libbeam/core/otp/bif.tab", "39f32210feb58f9c60482d7b97db10d21c53a988207fd7a81221ff3506331564"),
    ("libbeam/tools/otp/beam_makeops", "40f5befb1cb6920e69f8bc4340931b13bfc52345eb0e43b4aebf72eb1c464d65"),
];

/// How many of the requested functions OTP declares as native BIFs.
const REQUESTED: usize = 188;
const DIRECT_NATIVE: usize = 138;

fn digest(path: &Path) -> Result<String> {
    Ok(sha256_hex(&crate::read(path)?))
}

/// Every committed input that changed since its review, as messages.
pub fn committed_inputs(repo: &Path) -> Result<Vec<String>> {
    let mut failures = Vec::new();
    for (path, expected) in GENERATOR_INPUTS {
        let actual = digest(&repo.join(path))?;
        if actual != expected {
            failures.push(format!("{path} has SHA-256 {actual}, not the reviewed {expected}"));
        }
    }
    for (_, admitted, original, profile) in OPCODE_INPUTS {
        let expected = profile.unwrap_or(original);
        let actual = digest(&repo.join(admitted))?;
        if actual != expected {
            failures.push(format!("{admitted} has SHA-256 {actual}, not the reviewed {expected}"));
        }
    }
    Ok(failures)
}

/// Every check against OTP's tree that fails, as messages.
pub fn against_otp(otp: &Path, repo: &Path) -> Result<Vec<String>> {
    let mut failures = committed_inputs(repo)?;
    let originals = ORIGINALS.iter().copied().chain(OPCODE_INPUTS.iter().map(|&(path, _, sha, _)| (path, sha)));
    for (path, expected) in originals {
        let actual = digest(&otp.join(path))?;
        if actual != expected {
            failures.push(format!("OTP's {path} has SHA-256 {actual}, not the reviewed {expected}"));
        }
    }

    let report = inventory::audit(otp, repo, &repo.join(inventory::REQUEST))?;
    failures.extend(pinned_inventory(&report));
    failures.extend(preloaded_dependencies(otp, repo)?);

    let native = String::from_utf8_lossy(&crate::read(&otp.join("erts/emulator/beam/beam_common.c"))?).into_owned();
    let owned = String::from_utf8_lossy(&crate::read(&repo.join("libbeam/core/exception.c"))?).into_owned();
    for name in ["error_atom", "exception_tag"] {
        if array_values(&native, name)? != array_values(&owned, name)? {
            failures.push(format!("libbeam/core/exception.c's {name} differs from OTP's beam_common.c"));
        }
    }
    Ok(failures)
}

/// Every requested function has a native body or a preloaded definition to
/// review, and the counts are the reviewed ones.
fn pinned_inventory(report: &Value) -> Vec<String> {
    let mut failures = Vec::new();
    if report["requested_count"] != REQUESTED || report["direct_native_declarations"] != DIRECT_NATIVE {
        failures.push(format!(
            "the BIF inventory has {} requested and {} native functions, not {REQUESTED} and {DIRECT_NATIVE}",
            report["requested_count"], report["direct_native_declarations"]
        ));
    }
    for row in report["entries"].as_array().into_iter().flatten() {
        let name = format!("{}/{}", row["function"].as_str().unwrap_or("?"), row["arity"]);
        let empty = |key: &str| row[key].as_array().is_none_or(Vec::is_empty);
        if !row["native_declaration"].is_null() && empty("native_source_candidates") {
            failures.push(format!("OTP declares {name} native but no C body defines it"));
        }
        if row["native_declaration"].is_null() && empty("preloaded_head_candidate_lines") {
            failures.push(format!("{name} is neither native nor defined in erlang.erl"));
        }
    }
    failures
}

/// erlang.erl defines every requested function, as the preloaded audit
/// escript reads its AST.
fn preloaded_dependencies(otp: &Path, repo: &Path) -> Result<Vec<String>> {
    let output = tools::run(
        Command::new("escript")
            .arg(repo.join("libbeam/tools/audit_preloaded_dependencies.escript"))
            .arg(otp.join("erts/preloaded/src/erlang.erl")),
        "audit_preloaded_dependencies.escript",
    )?;
    let report: Value = match serde_json::from_slice(&output.stdout) {
        Ok(report) => report,
        Err(error) => bail!("audit_preloaded_dependencies.escript printed invalid JSON: {error}"),
    };
    let mut functions: BTreeMap<Mfa, &Value> = BTreeMap::new();
    for function in report["functions"].as_array().into_iter().flatten() {
        let key = Mfa {
            function: function["name"].as_str().unwrap_or_default().to_string(),
            arity: function["arity"].as_u64().unwrap_or(u64::MAX) as u32,
        };
        if functions.insert(key.clone(), function).is_some() {
            bail!("erlang.erl's AST defines {}/{} twice", key.function, key.arity);
        }
    }
    let mut failures = Vec::new();
    let request = String::from_utf8_lossy(&crate::read(&repo.join(inventory::REQUEST))?).into_owned();
    for mfa in inventory::requested(&request)? {
        if !functions.contains_key(&mfa) {
            failures.push(format!("erlang.erl doesn't define requested {}/{}", mfa.function, mfa.arity));
        }
    }
    let get = |name: &str, arity| functions.get(&Mfa { function: name.into(), arity }).copied();
    match get("apply", 2) {
        Some(apply) if apply["static_calls"][0]["name"] == "apply" && apply["nif_stub"] == false => {}
        _ => failures.push("erlang:apply/2 is no longer a plain call to apply".into()),
    }
    if get("node", 0).is_none_or(|node| node["nif_stub"] != true) {
        failures.push("erlang:node/0 is no longer a NIF stub".into());
    }
    Ok(failures)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn committed_generator_inputs_are_the_reviewed_ones() {
        assert_eq!(committed_inputs(&crate::repository()).unwrap(), Vec::<String>::new());
    }

    #[test]
    fn makeops_runs_the_reviewed_profile() {
        assert_eq!(crate::opcodes::MAKEOPS_FLAGS.join(" "), "-wordsize 64 -jit no -DUSE_VM_PROBES=0");
        let inputs: Vec<&str> = OPCODE_INPUTS.iter().map(|(_, admitted, _, _)| *admitted).collect();
        let expected: Vec<String> =
            crate::opcodes::MAKEOPS_INPUTS.iter().map(|name| format!("libbeam/core/otp/opcodes/{name}")).collect();
        assert_eq!(inputs, expected);
    }
}
