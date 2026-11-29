//! Names that reach libbeam or the routing table, checked once at the edge.

use std::fmt;
use std::str::FromStr;

use serde::{Deserialize, Deserializer, Serialize, Serializer};
use sha2::{Digest, Sha256 as Sha256Hasher};

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{kind} {value:?} is invalid: {rule}")]
pub struct NameError {
    kind: &'static str,
    value: String,
    rule: &'static str,
}

fn invalid(kind: &'static str, value: &str, rule: &'static str) -> NameError {
    let value: String = value.chars().take(80).collect();
    NameError { kind, value, rule }
}

macro_rules! string_name {
    ($name:ident) => {
        impl $name {
            pub fn as_str(&self) -> &str {
                &self.0
            }
        }

        impl fmt::Display for $name {
            fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
                f.write_str(&self.0)
            }
        }

        impl Serialize for $name {
            fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
                serializer.serialize_str(&self.0)
            }
        }

        impl<'de> Deserialize<'de> for $name {
            fn deserialize<D: Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
                let raw = String::deserialize(deserializer)?;
                raw.parse().map_err(serde::de::Error::custom)
            }
        }
    };
}

/// A worker's name: what sockets, the control API and logs call it.
#[derive(Debug, Clone, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct WorkerName(String);
string_name!(WorkerName);

impl FromStr for WorkerName {
    type Err = NameError;
    fn from_str(value: &str) -> Result<Self, NameError> {
        let bytes = value.as_bytes();
        let valid = (1..=63).contains(&bytes.len())
            && bytes[0].is_ascii_lowercase()
            && bytes.iter().all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_' || b == b'-');
        if valid {
            Ok(WorkerName(value.to_owned()))
        } else {
            Err(invalid("worker name", value, "use 1-63 of a-z, 0-9, _ and -, starting with a letter"))
        }
    }
}

/// A BEAM module name as the artifact contract allows it: an Elixir alias
/// (`Elixir.Foo.Bar`) or an Erlang atom (`foo_bar`).
#[derive(Debug, Clone, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct ModuleName(String);
string_name!(ModuleName);

impl FromStr for ModuleName {
    type Err = NameError;
    fn from_str(value: &str) -> Result<Self, NameError> {
        let segment = |s: &str| !s.is_empty() && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_');
        let valid = value.len() <= 255
            && match value.strip_prefix("Elixir.") {
                Some(alias) => alias.split('.').all(segment),
                None => {
                    let bytes = value.as_bytes();
                    !bytes.is_empty()
                        && bytes[0].is_ascii_lowercase()
                        && bytes.iter().all(|&b| b.is_ascii_alphanumeric() || b == b'_' || b == b'@')
                }
            };
        if valid {
            Ok(ModuleName(value.to_owned()))
        } else {
            Err(invalid("module name", value, "expected Elixir.Alias.Parts or a lowercase Erlang atom"))
        }
    }
}

/// An entrypoint function name.
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub struct FunctionName(String);
string_name!(FunctionName);

impl FromStr for FunctionName {
    type Err = NameError;
    fn from_str(value: &str) -> Result<Self, NameError> {
        let bytes = value.as_bytes();
        let valid = (1..=255).contains(&bytes.len())
            && (bytes[0].is_ascii_lowercase() || bytes[0] == b'_')
            && bytes.iter().all(|&b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_');
        if valid {
            Ok(FunctionName(value.to_owned()))
        } else {
            Err(invalid("function name", value, "expected a-z, 0-9 and _, starting with a letter or _"))
        }
    }
}

/// A SHA-256 digest, written as 64 lowercase hex digits.
#[derive(Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Sha256([u8; 32]);

impl Sha256 {
    pub fn of(bytes: &[u8]) -> Sha256 {
        Sha256(Sha256Hasher::digest(bytes).into())
    }

    pub fn from_bytes(bytes: [u8; 32]) -> Sha256 {
        Sha256(bytes)
    }

    /// The first 12 hex digits, for logs.
    pub fn short(&self) -> String {
        self.to_string()[..12].to_owned()
    }
}

impl fmt::Display for Sha256 {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        for byte in self.0 {
            write!(f, "{byte:02x}")?;
        }
        Ok(())
    }
}

impl fmt::Debug for Sha256 {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Sha256({self})")
    }
}

impl FromStr for Sha256 {
    type Err = NameError;
    fn from_str(value: &str) -> Result<Self, NameError> {
        let rule = "expected 64 lowercase hex digits";
        let bytes = value.as_bytes();
        if bytes.len() != 64 {
            return Err(invalid("sha256", value, rule));
        }
        let digit = |b: u8| match b {
            b'0'..=b'9' => Some(b - b'0'),
            b'a'..=b'f' => Some(b - b'a' + 10),
            _ => None,
        };
        let mut out = [0u8; 32];
        for (i, pair) in bytes.as_chunks::<2>().0.iter().enumerate() {
            match (digit(pair[0]), digit(pair[1])) {
                (Some(high), Some(low)) => out[i] = high << 4 | low,
                _ => return Err(invalid("sha256", value, rule)),
            }
        }
        Ok(Sha256(out))
    }
}

impl Serialize for Sha256 {
    fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
        serializer.collect_str(self)
    }
}

impl<'de> Deserialize<'de> for Sha256 {
    fn deserialize<D: Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
        let raw = String::deserialize(deserializer)?;
        raw.parse().map_err(serde::de::Error::custom)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn worker_names() {
        for good in ["a", "hello", "hello-world_2", &"a".repeat(63)] {
            assert!(good.parse::<WorkerName>().is_ok(), "{good}");
        }
        for bad in ["", "Hello", "1a", "-a", "a.b", "a b", &"a".repeat(64)] {
            assert!(bad.parse::<WorkerName>().is_err(), "{bad}");
        }
    }

    #[test]
    fn module_names_follow_the_artifact_contract() {
        for good in ["Elixir.HelloWorker", "Elixir.A.B_c.D1", "erlang_worker", "gleam@dynamic", "a"] {
            assert!(good.parse::<ModuleName>().is_ok(), "{good}");
        }
        for bad in ["", "Elixir.", "Elixir.A..B", "Elixir.A-B", "Foo", "_foo", "foo-bar", "foo.bar"] {
            assert!(bad.parse::<ModuleName>().is_err(), "{bad}");
        }
    }

    #[test]
    fn function_names() {
        for good in ["handle", "__midgard_call__", "a1"] {
            assert!(good.parse::<FunctionName>().is_ok(), "{good}");
        }
        for bad in ["", "Handle", "1a", "a-b", "a?"] {
            assert!(bad.parse::<FunctionName>().is_err(), "{bad}");
        }
    }

    #[test]
    fn sha256_round_trips_as_lowercase_hex() {
        let digest = Sha256::of(b"abc");
        let hex = digest.to_string();
        assert_eq!(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        assert_eq!(hex.parse::<Sha256>().unwrap(), digest);
        assert!(hex.to_uppercase().parse::<Sha256>().is_err());
        assert!(hex[1..].parse::<Sha256>().is_err());
    }
}
