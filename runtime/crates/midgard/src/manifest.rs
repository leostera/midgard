//! Packer's artifact manifest (RFD0002, RFD0003), checked exactly as the
//! platform's `Shipment.read/1` checks it, and the version a manifest names.

use serde::{Deserialize, Serialize};
use serde_json::{Map, Value};

use crate::names::{FunctionName, ModuleName, Sha256};

pub const MAX_MANIFEST_BYTES: usize = 262_144;
pub const MAX_MODULES: usize = 512;
pub const MAX_MODULE_BYTES: usize = 2_000_000;
pub const MAX_TOTAL_BYTES: usize = 32_000_000;

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{0}")]
pub struct ManifestError(String);

fn reject(message: impl Into<String>) -> ManifestError {
    ManifestError(message.into())
}

/// How the entrypoint's input and output bytes are framed.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum Protocol {
    /// HTTP-shaped request and response frames.
    #[serde(rename = "midgard.bytes.v1")]
    MidgardBytesV1,
    /// The request body in, the response body out.
    #[serde(rename = "raw.bytes.v1")]
    RawBytesV1,
}

impl Protocol {
    pub fn as_str(self) -> &'static str {
        match self {
            Protocol::MidgardBytesV1 => "midgard.bytes.v1",
            Protocol::RawBytesV1 => "raw.bytes.v1",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Language {
    Elixir,
    Erlang,
    Gleam,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct Entrypoint {
    pub module: ModuleName,
    pub function: FunctionName,
    pub protocol: Protocol,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ModuleRecord {
    pub name: ModuleName,
    pub owner: String,
    pub sha256: Sha256,
    pub size: usize,
}

/// A checked manifest: a sorted, unique module group with an entrypoint
/// owned by the application.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Manifest {
    pub application: String,
    pub language: Language,
    pub entrypoint: Entrypoint,
    pub modules: Vec<ModuleRecord>,
}

/// What a version runs, by content: the same entrypoint and module hashes are
/// the same version, whatever compiler metadata says.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct VersionId(pub Sha256);

impl std::fmt::Display for VersionId {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        self.0.fmt(f)
    }
}

impl Serialize for VersionId {
    fn serialize<S: serde::Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
        self.0.serialize(serializer)
    }
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawManifest {
    format: String,
    format_version: u64,
    application: String,
    entrypoint: RawEntrypoint,
    compiler: Map<String, Value>,
    target: RawTarget,
    #[allow(dead_code)]
    dependencies: Vec<Value>,
    modules: Vec<RawModule>,
    required_capabilities: Vec<Value>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawEntrypoint {
    module: String,
    function: String,
    arity: u64,
    protocol: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawTarget {
    runtime: String,
    contract: String,
    execution: String,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RawModule {
    name: String,
    owner: String,
    path: String,
    size: u64,
    sha256: String,
}

fn application_name(value: &str) -> bool {
    let bytes = value.as_bytes();
    !bytes.is_empty()
        && bytes[0].is_ascii_lowercase()
        && bytes.iter().all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
}

impl Manifest {
    /// Parses `manifest.json` bytes.
    pub fn parse(bytes: &[u8]) -> Result<Manifest, ManifestError> {
        if bytes.is_empty() || bytes.len() > MAX_MANIFEST_BYTES {
            return Err(reject(format!("manifest must be 1 to {MAX_MANIFEST_BYTES} bytes")));
        }
        let raw: RawManifest =
            serde_json::from_slice(bytes).map_err(|error| reject(format!("invalid manifest: {error}")))?;
        Manifest::check(raw)
    }

    /// Checks a manifest that arrived inside a JSON document.
    pub fn from_value(value: Value) -> Result<Manifest, ManifestError> {
        let raw: RawManifest =
            serde_json::from_value(value).map_err(|error| reject(format!("invalid manifest: {error}")))?;
        Manifest::check(raw)
    }

    fn check(raw: RawManifest) -> Result<Manifest, ManifestError> {
        if raw.format != "midgard.beam" || !(1..=2).contains(&raw.format_version) {
            return Err(reject(format!(
                "unsupported artifact format {:?} version {}; this runtime reads midgard.beam versions 1 and 2",
                raw.format, raw.format_version
            )));
        }
        if !raw.required_capabilities.is_empty() {
            return Err(reject("the artifact requires capabilities this runtime doesn't grant"));
        }
        let target = &raw.target;
        if (target.runtime.as_str(), target.contract.as_str(), target.execution.as_str())
            != ("libbeam", "provisional-isolate-v1", "not_verified")
        {
            return Err(reject("unsupported artifact target; expected libbeam provisional-isolate-v1"));
        }
        if !application_name(&raw.application) {
            return Err(reject(format!("invalid application name {:?}", raw.application)));
        }
        let entry = raw.entrypoint;
        if entry.arity != 1 {
            return Err(reject("the entrypoint must have arity 1"));
        }
        let protocol = match entry.protocol.as_str() {
            "midgard.bytes.v1" => Protocol::MidgardBytesV1,
            "raw.bytes.v1" => Protocol::RawBytesV1,
            other => return Err(reject(format!("unsupported worker protocol {other:?}"))),
        };
        let entrypoint = Entrypoint {
            module: entry.module.parse().map_err(|e: crate::names::NameError| reject(e.to_string()))?,
            function: entry.function.parse().map_err(|e: crate::names::NameError| reject(e.to_string()))?,
            protocol,
        };
        let language = language(raw.format_version, &raw.compiler, &entrypoint.module)?;

        if raw.modules.is_empty() || raw.modules.len() > MAX_MODULES {
            return Err(reject(format!("an artifact has 1 to {MAX_MODULES} modules")));
        }
        let mut modules = Vec::with_capacity(raw.modules.len());
        let mut total = 0usize;
        for module in raw.modules {
            let name: ModuleName = module.name.parse().map_err(|e: crate::names::NameError| reject(e.to_string()))?;
            if !application_name(&module.owner) {
                return Err(reject(format!("module {name} has an invalid owner {:?}", module.owner)));
            }
            if module.path != format!("modules/{name}.beam") {
                return Err(reject(format!("module {name} must live at modules/{name}.beam")));
            }
            let size = usize::try_from(module.size).unwrap_or(usize::MAX);
            if !(1..=MAX_MODULE_BYTES).contains(&size) {
                return Err(reject(format!("module {name} must be 1 to {MAX_MODULE_BYTES} bytes")));
            }
            total += size;
            if total > MAX_TOTAL_BYTES {
                return Err(reject(format!("the modules exceed {MAX_TOTAL_BYTES} bytes together")));
            }
            let sha256 = module.sha256.parse().map_err(|e: crate::names::NameError| reject(e.to_string()))?;
            if let Some(previous) = modules.last().map(|m: &ModuleRecord| &m.name)
                && previous.as_str() >= name.as_str()
            {
                return Err(reject(format!("modules must be sorted and unique; {name} follows {previous}")));
            }
            modules.push(ModuleRecord { name, owner: module.owner, sha256, size });
        }
        if !modules.iter().any(|m| m.name == entrypoint.module && m.owner == raw.application) {
            return Err(reject(format!(
                "the entrypoint module {} isn't one of the application's modules",
                entrypoint.module
            )));
        }
        Ok(Manifest { application: raw.application, language, entrypoint, modules })
    }

    pub fn total_bytes(&self) -> usize {
        self.modules.iter().map(|m| m.size).sum()
    }

    pub fn version(&self) -> VersionId {
        let mut canonical = String::from("midgard.version.v1\n");
        let entry = &self.entrypoint;
        canonical.push_str(&format!("{} {} {}\n", entry.module, entry.function, entry.protocol.as_str()));
        for module in &self.modules {
            canonical.push_str(&format!("{} {}\n", module.name, module.sha256));
        }
        VersionId(Sha256::of(canonical.as_bytes()))
    }
}

fn language(format_version: u64, compiler: &Map<String, Value>, entry: &ModuleName) -> Result<Language, ManifestError> {
    let strings = |keys: [&str; 2]| {
        compiler.len() == 2 && keys.iter().all(|key| compiler.get(*key).is_some_and(Value::is_string))
    };
    match format_version {
        2 if strings(["gleam_version", "otp_release"]) => Ok(Language::Gleam),
        1 if strings(["elixir_version", "otp_release"]) => {
            Ok(if entry.as_str().starts_with("Elixir.") { Language::Elixir } else { Language::Erlang })
        }
        _ => Err(reject("unsupported compiler metadata")),
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use serde_json::json;

    pub fn manifest_json(modules: &[(&str, &[u8])]) -> Value {
        json!({
            "format": "midgard.beam",
            "format_version": 1,
            "application": "demo",
            "entrypoint": {"module": modules[0].0, "function": "handle", "arity": 1, "protocol": "midgard.bytes.v1"},
            "compiler": {"elixir_version": "1.21.0", "otp_release": "29"},
            "target": {"runtime": "libbeam", "contract": "provisional-isolate-v1", "execution": "not_verified"},
            "dependencies": [],
            "modules": modules.iter().map(|(name, bytes)| json!({
                "name": name,
                "owner": "demo",
                "path": format!("modules/{name}.beam"),
                "size": bytes.len(),
                "sha256": Sha256::of(bytes).to_string(),
            })).collect::<Vec<_>>(),
            "required_capabilities": [],
        })
    }

    #[test]
    fn accepts_a_packer_manifest() {
        let manifest = Manifest::from_value(manifest_json(&[("demo", b"one"), ("demo_lib", b"two")])).unwrap();
        assert_eq!(manifest.language, Language::Erlang);
        assert_eq!(manifest.entrypoint.protocol, Protocol::MidgardBytesV1);
        assert_eq!(manifest.total_bytes(), 6);
    }

    #[test]
    fn versions_name_what_runs() {
        let a = manifest_json(&[("demo", b"one")]);
        let mut b = a.clone();
        b["compiler"]["elixir_version"] = json!("1.22.0");
        let mut c = a.clone();
        c["modules"][0]["sha256"] = json!(Sha256::of(b"changed").to_string());
        let version = |v: &Value| Manifest::from_value(v.clone()).unwrap().version();
        assert_eq!(version(&a), version(&b));
        assert_ne!(version(&a), version(&c));
    }

    #[test]
    fn rejects_what_shipment_read_rejects() {
        let base = manifest_json(&[("demo", b"one"), ("demo_lib", b"two")]);
        type Mutation = Box<dyn Fn(&mut Value)>;
        let cases: Vec<(&str, Mutation)> = vec![
            ("unknown field", Box::new(|m| m["extra"] = json!(1))),
            ("format", Box::new(|m| m["format_version"] = json!(3))),
            ("capabilities", Box::new(|m| m["required_capabilities"] = json!(["net"]))),
            ("target", Box::new(|m| m["target"]["execution"] = json!("verified"))),
            ("arity", Box::new(|m| m["entrypoint"]["arity"] = json!(2))),
            ("protocol", Box::new(|m| m["entrypoint"]["protocol"] = json!("json.v1"))),
            ("unsorted", Box::new(|m| m["modules"].as_array_mut().unwrap().reverse())),
            ("path", Box::new(|m| m["modules"][0]["path"] = json!("../demo.beam"))),
            ("size", Box::new(|m| m["modules"][0]["size"] = json!(0))),
            ("hash", Box::new(|m| m["modules"][0]["sha256"] = json!("ABC"))),
            ("entry owner", Box::new(|m| m["modules"][0]["owner"] = json!("other"))),
            ("entry missing", Box::new(|m| m["entrypoint"]["module"] = json!("absent"))),
            ("compiler", Box::new(|m| m["compiler"] = json!({"gleam_version": "1", "otp_release": "29"}))),
        ];
        for (case, mutate) in cases {
            let mut manifest = base.clone();
            mutate(&mut manifest);
            assert!(Manifest::from_value(manifest).is_err(), "{case} should be rejected");
        }
    }
}
