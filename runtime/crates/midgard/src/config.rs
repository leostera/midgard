//! `midgard.json`, schema version 1: which workers to deploy at startup and
//! which sockets serve them. Parsed strictly; unknown fields are errors.
//!
//! A worker entry's `limits` and `clock` are the same settings a control-API
//! deploy takes, so a config file is only deploys submitted at startup.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::time::Duration;

use serde::{Deserialize, Serialize};

use crate::names::WorkerName;

/// The newest compatibility date this binary implements. Configs may pin any
/// date up to it; later dates name semantics this binary doesn't have.
pub const COMPATIBILITY_DATE: &str = "2026-11-29";

pub const DEFAULT_REQUEST_TIMEOUT_MS: u64 = 10_000;
pub const DEFAULT_MAX_QUEUED: u32 = 1_024;

#[derive(Debug, thiserror::Error)]
pub enum ConfigError {
    #[error("cannot read {path}: {source}")]
    Read { path: PathBuf, source: std::io::Error },
    #[error("{path}: {message}")]
    Invalid { path: PathBuf, message: String },
}

/// A worker's resource limits, in user units.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
pub struct Limits {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub memory_mib: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub work_units: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub request_timeout_ms: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub max_queued: Option<u32>,
}

impl Limits {
    pub fn check(&self) -> Result<(), String> {
        if self.memory_mib.is_some_and(|mib| !(1..=1 << 20).contains(&mib)) {
            return Err("limits.memoryMib must be 1 to 1048576".into());
        }
        if self.work_units == Some(0) {
            return Err("limits.workUnits must be at least 1".into());
        }
        if self.request_timeout_ms.is_some_and(|ms| !(1..=3_600_000).contains(&ms)) {
            return Err("limits.requestTimeoutMs must be 1 to 3600000".into());
        }
        if self.max_queued.is_some_and(|n| n > 65_536) {
            return Err("limits.maxQueued must be at most 65536".into());
        }
        Ok(())
    }

    pub fn memory_bytes(&self) -> Option<usize> {
        self.memory_mib.map(|mib| (mib as usize) << 20)
    }

    pub fn request_timeout(&self) -> Duration {
        Duration::from_millis(self.request_timeout_ms.unwrap_or(DEFAULT_REQUEST_TIMEOUT_MS))
    }

    pub fn max_queued(&self) -> usize {
        self.max_queued.unwrap_or(DEFAULT_MAX_QUEUED) as usize
    }
}

/// Real time, or a virtual clock that moves only when told to (tests).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "mode", rename_all = "lowercase", try_from = "RawClock")]
pub enum Clock {
    #[default]
    Real,
    #[serde(rename_all = "camelCase")]
    Virtual { epoch_ms: u64, auto_advance: bool },
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
struct RawClock {
    mode: ClockMode,
    epoch_ms: Option<u64>,
    auto_advance: Option<bool>,
}

#[derive(Deserialize)]
#[serde(rename_all = "lowercase")]
enum ClockMode {
    Real,
    Virtual,
}

impl TryFrom<RawClock> for Clock {
    type Error = String;
    fn try_from(raw: RawClock) -> Result<Clock, String> {
        match raw.mode {
            ClockMode::Real if raw.epoch_ms.is_some() || raw.auto_advance.is_some() => {
                Err("clock: epochMs and autoAdvance apply only to {\"mode\": \"virtual\"}".into())
            }
            ClockMode::Real => Ok(Clock::Real),
            ClockMode::Virtual => Ok(Clock::Virtual {
                epoch_ms: raw.epoch_ms.unwrap_or(0),
                auto_advance: raw.auto_advance.unwrap_or(false),
            }),
        }
    }
}

/// How a worker runs, apart from its code.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
pub struct WorkerSettings {
    #[serde(default)]
    pub limits: Limits,
    #[serde(default)]
    pub clock: Clock,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
struct RawConfig {
    #[serde(rename = "$schema")]
    #[allow(dead_code)]
    schema: Option<String>,
    compatibility_date: String,
    #[serde(default)]
    workers: BTreeMap<String, RawWorker>,
    #[serde(default)]
    sockets: Vec<RawSocket>,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields, rename_all = "camelCase")]
struct RawWorker {
    artifact: String,
    #[serde(default)]
    limits: Limits,
    #[serde(default)]
    clock: Clock,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct RawSocket {
    address: String,
    worker: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WorkerConfig {
    pub name: WorkerName,
    pub artifact: PathBuf,
    pub settings: WorkerSettings,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SocketConfig {
    pub address: String,
    pub worker: WorkerName,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Config {
    pub compatibility_date: String,
    pub workers: Vec<WorkerConfig>,
    pub sockets: Vec<SocketConfig>,
}

/// A `YYYY-MM-DD` date no later than this binary's.
pub fn check_compatibility_date(date: &str) -> Result<(), String> {
    let digits = |range: std::ops::Range<usize>| date.get(range).is_some_and(|s| s.bytes().all(|b| b.is_ascii_digit()));
    let shaped =
        date.len() == 10 && digits(0..4) && &date[4..5] == "-" && digits(5..7) && &date[7..8] == "-" && digits(8..10);
    if !shaped {
        return Err(format!("compatibilityDate {date:?} must be YYYY-MM-DD"));
    }
    let month: u32 = date[5..7].parse().unwrap_or(0);
    let day: u32 = date[8..10].parse().unwrap_or(0);
    if !(1..=12).contains(&month) || !(1..=31).contains(&day) {
        return Err(format!("compatibilityDate {date:?} isn't a date"));
    }
    if date > COMPATIBILITY_DATE {
        return Err(format!(
            "compatibilityDate {date} is newer than this midgard, which supports dates up to {COMPATIBILITY_DATE}; upgrade midgard"
        ));
    }
    Ok(())
}

/// Two sockets can't share an address, except port 0, which binds a fresh
/// port each time.
pub fn same_address(a: &str, b: &str) -> bool {
    a == b && !a.ends_with(":0")
}

/// `host:port`, where host is a name, an IPv4 address or a bracketed IPv6 one.
pub fn check_address(address: &str) -> Result<(), String> {
    let invalid = || format!("socket address {address:?} must be host:port");
    let (host, port) = address.rsplit_once(':').ok_or_else(invalid)?;
    if host.is_empty() || port.parse::<u16>().is_err() {
        return Err(invalid());
    }
    if host.contains(':') && !(host.starts_with('[') && host.ends_with(']')) {
        return Err(invalid());
    }
    Ok(())
}

impl Config {
    pub fn load(path: &Path) -> Result<Config, ConfigError> {
        let bytes = std::fs::read(path).map_err(|source| ConfigError::Read { path: path.to_owned(), source })?;
        let invalid = |message: String| ConfigError::Invalid { path: path.to_owned(), message };
        let raw: RawConfig = serde_json::from_slice(&bytes).map_err(|error| invalid(error.to_string()))?;
        let base = path.parent().unwrap_or(Path::new("."));
        Config::check(raw, base).map_err(invalid)
    }

    pub fn parse(json: &str, base: &Path) -> Result<Config, String> {
        let raw: RawConfig = serde_json::from_str(json).map_err(|error| error.to_string())?;
        Config::check(raw, base)
    }

    fn check(raw: RawConfig, base: &Path) -> Result<Config, String> {
        check_compatibility_date(&raw.compatibility_date)?;
        let mut workers = Vec::with_capacity(raw.workers.len());
        for (name, worker) in raw.workers {
            let name: WorkerName = name.parse().map_err(|error: crate::names::NameError| error.to_string())?;
            worker.limits.check().map_err(|error| format!("workers.{name}: {error}"))?;
            if worker.artifact.is_empty() {
                return Err(format!("workers.{name}.artifact must be a path"));
            }
            let settings = WorkerSettings { limits: worker.limits, clock: worker.clock };
            workers.push(WorkerConfig { name, artifact: base.join(&worker.artifact), settings });
        }
        let mut sockets: Vec<SocketConfig> = Vec::with_capacity(raw.sockets.len());
        for socket in raw.sockets {
            check_address(&socket.address)?;
            let worker: WorkerName =
                socket.worker.parse().map_err(|error: crate::names::NameError| error.to_string())?;
            if sockets.iter().any(|s| same_address(&s.address, &socket.address)) {
                return Err(format!("socket address {} is listed twice", socket.address));
            }
            sockets.push(SocketConfig { address: socket.address, worker });
        }
        Ok(Config { compatibility_date: raw.compatibility_date, workers, sockets })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(json: &str) -> Result<Config, String> {
        Config::parse(json, Path::new("/srv/app"))
    }

    #[test]
    fn parses_the_documented_shape() {
        let config = parse(
            r#"{
              "$schema": "https://midgard.leostera.dev/schemas/midgard.v1.json",
              "compatibilityDate": "2026-11-28",
              "workers": {
                "app": {"artifact": "./app.midgard", "limits": {"memoryMib": 64, "requestTimeoutMs": 500}},
                "clocked": {"artifact": "/abs/c.midgard", "clock": {"mode": "virtual", "epochMs": 5, "autoAdvance": true}}
              },
              "sockets": [{"address": "127.0.0.1:8080", "worker": "app"}, {"address": "[::1]:0", "worker": "later"}]
            }"#,
        )
        .unwrap();
        assert_eq!(config.workers[0].artifact, Path::new("/srv/app/./app.midgard"));
        assert_eq!(config.workers[0].settings.limits.memory_bytes(), Some(64 << 20));
        assert_eq!(config.workers[0].settings.limits.request_timeout(), Duration::from_millis(500));
        assert_eq!(config.workers[1].artifact, Path::new("/abs/c.midgard"));
        assert_eq!(config.workers[1].settings.clock, Clock::Virtual { epoch_ms: 5, auto_advance: true });
        assert_eq!(config.sockets[1].worker.as_str(), "later");
    }

    #[test]
    fn rejects_mistakes_by_name() {
        let cases = [
            (r#"{"compatibilityDate": "2026-11-28", "worker": {}}"#, "unknown field `worker`"),
            (r#"{"workers": {}}"#, "missing field `compatibilityDate`"),
            (r#"{"compatibilityDate": "2099-01-01"}"#, "upgrade midgard"),
            (r#"{"compatibilityDate": "28/11/2026"}"#, "YYYY-MM-DD"),
            (r#"{"compatibilityDate": "2026-11-28", "workers": {"App": {"artifact": "a"}}}"#, "worker name"),
            (
                r#"{"compatibilityDate": "2026-11-28", "workers": {"a": {"artifact": "a", "limits": {"cpuMs": 5}}}}"#,
                "unknown field `cpuMs`",
            ),
            (
                r#"{"compatibilityDate": "2026-11-28", "workers": {"a": {"artifact": "a", "limits": {"memoryMib": 0}}}}"#,
                "memoryMib",
            ),
            (
                r#"{"compatibilityDate": "2026-11-28", "workers": {"a": {"artifact": "a", "clock": {"mode": "fake"}}}}"#,
                "unknown variant `fake`",
            ),
            (
                r#"{"compatibilityDate": "2026-11-28", "workers": {"a": {"artifact": "a", "clock": {"mode": "real", "epochMs": 1}}}}"#,
                "only to",
            ),
            (r#"{"compatibilityDate": "2026-11-28", "sockets": [{"address": "8080", "worker": "a"}]}"#, "host:port"),
            (
                r#"{"compatibilityDate": "2026-11-28", "sockets": [{"address": "a:1", "worker": "a"}, {"address": "a:1", "worker": "b"}]}"#,
                "twice",
            ),
        ];
        for (json, needle) in cases {
            let error = parse(json).unwrap_err();
            assert!(error.contains(needle), "{json}: {error}");
        }
    }
}
