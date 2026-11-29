//! Modules by content: SHA-256 to BEAM bytes, in memory. Deploys name modules
//! by hash, so a redeploy uploads only what changed.

use std::collections::HashMap;
use std::sync::{Arc, Mutex};
use std::time::Instant;

use crate::manifest::{MAX_MODULE_BYTES, Manifest};
use crate::names::Sha256;

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum StoreError {
    #[error("the bytes hash to {actual}, not {expected}")]
    Mismatch { expected: Sha256, actual: Sha256 },
    #[error("a module is 1 to {MAX_MODULE_BYTES} bytes")]
    Size,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Stored {
    New,
    Existing,
}

struct Entry {
    bytes: Arc<[u8]>,
    used: Instant,
}

/// Holds up to `capacity` bytes. Past it, the least recently used modules
/// that no live version holds are forgotten; a later deploy that needs one
/// asks for it again.
pub struct ModuleStore {
    capacity: usize,
    inner: Mutex<Inner>,
}

struct Inner {
    entries: HashMap<Sha256, Entry>,
    bytes: usize,
}

impl ModuleStore {
    pub fn new(capacity: usize) -> ModuleStore {
        ModuleStore { capacity, inner: Mutex::new(Inner { entries: HashMap::new(), bytes: 0 }) }
    }

    /// Stores `bytes` under `expected`, which they must hash to.
    pub fn put(&self, expected: Sha256, bytes: Vec<u8>) -> Result<Stored, StoreError> {
        if bytes.is_empty() || bytes.len() > MAX_MODULE_BYTES {
            return Err(StoreError::Size);
        }
        let actual = Sha256::of(&bytes);
        if actual != expected {
            return Err(StoreError::Mismatch { expected, actual });
        }
        Ok(self.insert(actual, Arc::from(bytes)))
    }

    /// Stores modules already checked against their hash, such as an
    /// artifact's.
    pub fn insert(&self, sha256: Sha256, bytes: Arc<[u8]>) -> Stored {
        let mut inner = self.inner.lock().unwrap();
        let now = Instant::now();
        if let Some(entry) = inner.entries.get_mut(&sha256) {
            entry.used = now;
            return Stored::Existing;
        }
        inner.bytes += bytes.len();
        inner.entries.insert(sha256, Entry { bytes, used: now });
        inner.evict(self.capacity);
        Stored::New
    }

    /// The manifest's modules in order, or the hashes this store lacks.
    pub fn resolve(&self, manifest: &Manifest) -> Result<Vec<Arc<[u8]>>, Vec<Sha256>> {
        let mut inner = self.inner.lock().unwrap();
        let now = Instant::now();
        let mut found = Vec::with_capacity(manifest.modules.len());
        let mut missing = Vec::new();
        for record in &manifest.modules {
            match inner.entries.get_mut(&record.sha256) {
                Some(entry) => {
                    entry.used = now;
                    found.push(Arc::clone(&entry.bytes));
                }
                None => missing.push(record.sha256),
            }
        }
        if missing.is_empty() { Ok(found) } else { Err(missing) }
    }

    pub fn usage(&self) -> (usize, usize) {
        let inner = self.inner.lock().unwrap();
        (inner.entries.len(), inner.bytes)
    }
}

impl Inner {
    fn evict(&mut self, capacity: usize) {
        if self.bytes <= capacity {
            return;
        }
        let mut idle: Vec<(Instant, Sha256)> = self
            .entries
            .iter()
            .filter(|(_, entry)| Arc::strong_count(&entry.bytes) == 1)
            .map(|(sha256, entry)| (entry.used, *sha256))
            .collect();
        idle.sort();
        for (_, sha256) in idle {
            if self.bytes <= capacity {
                break;
            }
            if let Some(entry) = self.entries.remove(&sha256) {
                self.bytes -= entry.bytes.len();
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::manifest::tests::manifest_json;

    #[test]
    fn stores_by_hash_and_reports_what_is_missing() {
        let store = ModuleStore::new(1 << 20);
        let manifest = Manifest::from_value(manifest_json(&[("demo", b"one"), ("demo_lib", b"two")])).unwrap();
        assert_eq!(store.resolve(&manifest).unwrap_err(), vec![Sha256::of(b"one"), Sha256::of(b"two")]);
        assert_eq!(store.put(Sha256::of(b"one"), b"one".to_vec()).unwrap(), Stored::New);
        assert_eq!(store.put(Sha256::of(b"one"), b"one".to_vec()).unwrap(), Stored::Existing);
        assert!(matches!(store.put(Sha256::of(b"two"), b"TWO".to_vec()), Err(StoreError::Mismatch { .. })));
        assert_eq!(store.resolve(&manifest).unwrap_err(), vec![Sha256::of(b"two")]);
        store.put(Sha256::of(b"two"), b"two".to_vec()).unwrap();
        let modules = store.resolve(&manifest).unwrap();
        assert_eq!(&modules[1][..], b"two");
    }

    #[test]
    fn evicts_idle_modules_but_never_held_ones() {
        let store = ModuleStore::new(6);
        store.put(Sha256::of(b"aaaa"), b"aaaa".to_vec()).unwrap();
        let held = Manifest::from_value(manifest_json(&[("demo", b"aaaa")])).unwrap();
        let modules = store.resolve(&held).unwrap();
        store.put(Sha256::of(b"bbbb"), b"bbbb".to_vec()).unwrap();
        // Over capacity: bbbb is idle and goes, aaaa is held and stays.
        assert_eq!(store.usage(), (1, 4));
        drop(modules);
        store.put(Sha256::of(b"cccc"), b"cccc".to_vec()).unwrap();
        assert_eq!(store.usage(), (1, 4));
        assert!(store.resolve(&held).is_err());
    }
}
