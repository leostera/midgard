//! BEAM files: the IFF container, the chunks packing reads, and stripping a
//! module down to the chunks that run.

use super::etf::{self, Term};

/// The chunks a shipped module keeps, as `Packer.Shake` keeps them (RFD0003).
/// Debug info, docs and Elixir's type-check data are dropped.
pub const KEPT_CHUNKS: [&[u8; 4]; 13] = [
    b"AtU8", b"Code", b"StrT", b"ImpT", b"ExpT", b"FunT", b"LitT", b"LocT", b"Attr", b"CInf", b"Line", b"Type", b"Meta",
];

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{0}")]
pub struct BeamError(String);

fn invalid(message: impl Into<String>) -> BeamError {
    BeamError(message.into())
}

/// A parsed BEAM container. Chunk contents are read on demand.
#[derive(Debug, Clone)]
pub struct Beam {
    bytes: Vec<u8>,
    chunks: Vec<Chunk>,
}

#[derive(Debug, Clone, Copy)]
struct Chunk {
    id: [u8; 4],
    start: usize,
    len: usize,
}

/// A remote function: `module:function/arity`.
#[derive(Debug, Clone, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Mfa {
    pub module: String,
    pub function: String,
    pub arity: u32,
}

/// A function a module defines, and the label of its entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Function {
    pub name: String,
    pub arity: u32,
    pub label: u32,
}

impl Beam {
    pub fn parse(bytes: Vec<u8>) -> Result<Beam, BeamError> {
        if bytes.len() < 12 || &bytes[0..4] != b"FOR1" || &bytes[8..12] != b"BEAM" {
            return Err(invalid("not a BEAM file"));
        }
        let form = u32::from_be_bytes(bytes[4..8].try_into().unwrap()) as usize;
        let end =
            form.checked_add(8).filter(|&end| end <= bytes.len()).ok_or_else(|| invalid("truncated BEAM file"))?;
        let mut chunks = Vec::new();
        let mut offset = 12;
        while offset < end {
            if end - offset < 8 {
                return Err(invalid("truncated chunk header"));
            }
            let id: [u8; 4] = bytes[offset..offset + 4].try_into().unwrap();
            let len = u32::from_be_bytes(bytes[offset + 4..offset + 8].try_into().unwrap()) as usize;
            let start = offset + 8;
            if len > end - start {
                return Err(invalid(format!("chunk {} runs past the end of the file", chunk_name(&id))));
            }
            if chunks.iter().any(|chunk: &Chunk| chunk.id == id) {
                return Err(invalid(format!("chunk {} appears twice", chunk_name(&id))));
            }
            chunks.push(Chunk { id, start, len });
            offset = start + padded(len);
        }
        Ok(Beam { bytes, chunks })
    }

    pub fn bytes(&self) -> &[u8] {
        &self.bytes
    }

    pub fn chunk(&self, id: &[u8; 4]) -> Option<&[u8]> {
        self.chunks.iter().find(|chunk| &chunk.id == id).map(|chunk| &self.bytes[chunk.start..chunk.start + chunk.len])
    }

    fn required(&self, id: &[u8; 4]) -> Result<&[u8], BeamError> {
        self.chunk(id).ok_or_else(|| invalid(format!("no {} chunk", chunk_name(id))))
    }

    /// The atom table, in order: atom 1, the module's name, comes first.
    pub fn atoms(&self) -> Result<Vec<String>, BeamError> {
        let (data, utf8) = match (self.chunk(b"AtU8"), self.chunk(b"Atom")) {
            (Some(data), _) => (data, true),
            (None, Some(data)) => (data, false),
            (None, None) => return Err(invalid("no atom chunk")),
        };
        let mut reader = Reader::new(data, "atom table");
        // Erlang/OTP 28 and later write a negative count, then each length in
        // the compact encoding; earlier releases a positive count and a byte.
        let count = reader.u32()? as i32;
        let long_form = count < 0;
        let count = count.unsigned_abs() as usize;
        let mut atoms = Vec::with_capacity(count.min(data.len()));
        for _ in 0..count {
            let length = if long_form { reader.compact_u()? as usize } else { reader.u8()? as usize };
            let text = reader.take(length)?;
            atoms.push(if utf8 {
                String::from_utf8(text.to_vec()).map_err(|_| invalid("atom is not UTF-8"))?
            } else {
                text.iter().map(|&b| b as char).collect()
            });
        }
        if atoms.is_empty() {
            return Err(invalid("empty atom table"));
        }
        Ok(atoms)
    }

    /// The module's name: its first atom.
    pub fn module_name(&self) -> Result<String, BeamError> {
        Ok(self.atoms()?.swap_remove(0))
    }

    pub fn imports(&self, atoms: &[String]) -> Result<Vec<Mfa>, BeamError> {
        let mut reader = Reader::new(self.required(b"ImpT")?, "import table");
        let count = reader.count(12)?;
        (0..count)
            .map(|_| {
                Ok(Mfa {
                    module: atom(atoms, reader.u32()?)?.to_owned(),
                    function: atom(atoms, reader.u32()?)?.to_owned(),
                    arity: reader.u32()?,
                })
            })
            .collect()
    }

    pub fn exports(&self, atoms: &[String]) -> Result<Vec<Function>, BeamError> {
        let mut reader = Reader::new(self.required(b"ExpT")?, "export table");
        let count = reader.count(12)?;
        (0..count)
            .map(|_| {
                Ok(Function {
                    name: atom(atoms, reader.u32()?)?.to_owned(),
                    arity: reader.u32()?,
                    label: reader.u32()?,
                })
            })
            .collect()
    }

    /// The literal table. Erlang/OTP 28 and later store it uncompressed after
    /// a zero word; earlier releases store the uncompressed size, then zlib.
    pub fn literals(&self) -> Result<Vec<Term>, BeamError> {
        let Some(data) = self.chunk(b"LitT") else { return Ok(Vec::new()) };
        let mut reader = Reader::new(data, "literal table");
        let uncompressed = reader.u32()? as usize;
        let inflated;
        let table = if uncompressed == 0 {
            &data[4..]
        } else {
            inflated = miniz_oxide::inflate::decompress_to_vec_zlib_with_limit(&data[4..], uncompressed)
                .map_err(|_| invalid("literal table doesn't inflate"))?;
            if inflated.len() != uncompressed {
                return Err(invalid("literal table inflates to the wrong size"));
            }
            &inflated[..]
        };
        let mut reader = Reader::new(table, "literal table");
        let count = reader.count(5)?;
        (0..count)
            .map(|index| {
                let size = reader.u32()? as usize;
                let bytes = reader.take(size)?;
                etf::decode(bytes).map_err(|error| invalid(format!("literal {index}: {error}")))
            })
            .collect()
    }

    /// The module with only [`KEPT_CHUNKS`], in their original order.
    pub fn strip(&self) -> Vec<u8> {
        let kept: Vec<&Chunk> = self.chunks.iter().filter(|chunk| KEPT_CHUNKS.contains(&&chunk.id)).collect();
        let size = 4 + kept.iter().map(|chunk| 8 + padded(chunk.len)).sum::<usize>();
        let mut out = Vec::with_capacity(8 + size);
        out.extend_from_slice(b"FOR1");
        out.extend_from_slice(&(size as u32).to_be_bytes());
        out.extend_from_slice(b"BEAM");
        for chunk in kept {
            out.extend_from_slice(&chunk.id);
            out.extend_from_slice(&(chunk.len as u32).to_be_bytes());
            out.extend_from_slice(&self.bytes[chunk.start..chunk.start + chunk.len]);
            out.resize(out.len() + padded(chunk.len) - chunk.len, 0);
        }
        out
    }
}

fn padded(len: usize) -> usize {
    len.div_ceil(4) * 4
}

fn chunk_name(id: &[u8; 4]) -> String {
    String::from_utf8_lossy(id).into_owned()
}

/// Atom `index` (1-based, as BEAM tables number them).
fn atom(atoms: &[String], index: u32) -> Result<&str, BeamError> {
    (index as usize)
        .checked_sub(1)
        .and_then(|i| atoms.get(i))
        .map(String::as_str)
        .ok_or_else(|| invalid(format!("atom index {index} is out of range")))
}

struct Reader<'a> {
    data: &'a [u8],
    offset: usize,
    what: &'static str,
}

impl<'a> Reader<'a> {
    fn new(data: &'a [u8], what: &'static str) -> Reader<'a> {
        Reader { data, offset: 0, what }
    }

    fn take(&mut self, count: usize) -> Result<&'a [u8], BeamError> {
        let end = self.offset.checked_add(count).filter(|&end| end <= self.data.len());
        let end = end.ok_or_else(|| invalid(format!("truncated {}", self.what)))?;
        let slice = &self.data[self.offset..end];
        self.offset = end;
        Ok(slice)
    }

    fn u8(&mut self) -> Result<u8, BeamError> {
        Ok(self.take(1)?[0])
    }

    fn u32(&mut self) -> Result<u32, BeamError> {
        Ok(u32::from_be_bytes(self.take(4)?.try_into().unwrap()))
    }

    /// A count of entries of at least `entry_size` bytes each.
    fn count(&mut self, entry_size: usize) -> Result<usize, BeamError> {
        let count = self.u32()? as usize;
        if count > (self.data.len() - self.offset) / entry_size {
            return Err(invalid(format!("{} count exceeds its chunk", self.what)));
        }
        Ok(count)
    }

    /// An unsigned value in BEAM's compact term encoding (tag `u`).
    fn compact_u(&mut self) -> Result<u64, BeamError> {
        let first = self.u8()?;
        if first & 0x07 != 0 {
            return Err(invalid(format!("{}: expected an unsigned compact value", self.what)));
        }
        if first & 0x08 == 0 {
            return Ok((first >> 4) as u64);
        }
        if first & 0x10 == 0 {
            return Ok((((first & 0xE0) as u64) << 3) | self.u8()? as u64);
        }
        let mut bytes = (first >> 5) as usize + 2;
        if bytes == 9 {
            bytes = self.compact_u()? as usize + 9;
        }
        if bytes > 8 {
            return Err(invalid(format!("{}: compact value too large", self.what)));
        }
        Ok(self.take(bytes)?.iter().fold(0u64, |value, &byte| (value << 8) | byte as u64))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn chunk(id: &[u8; 4], data: &[u8]) -> Vec<u8> {
        let mut out = id.to_vec();
        out.extend_from_slice(&(data.len() as u32).to_be_bytes());
        out.extend_from_slice(data);
        out.resize(out.len() + padded(data.len()) - data.len(), 0);
        out
    }

    fn container(chunks: &[Vec<u8>]) -> Vec<u8> {
        let body: Vec<u8> = chunks.concat();
        let mut out = b"FOR1".to_vec();
        out.extend_from_slice(&((body.len() + 4) as u32).to_be_bytes());
        out.extend_from_slice(b"BEAM");
        out.extend_from_slice(&body);
        out
    }

    #[test]
    fn reads_both_atom_table_forms() {
        // Erlang/OTP 28: count -2, lengths in the compact encoding (3 -> 0x30).
        let long =
            container(&[chunk(b"AtU8", &[0xFF, 0xFF, 0xFF, 0xFE, 0x30, b'f', b'o', b'o', 0x30, b'b', b'a', b'r'])]);
        assert_eq!(Beam::parse(long).unwrap().atoms().unwrap(), ["foo", "bar"]);
        let short = container(&[chunk(b"AtU8", &[0, 0, 0, 2, 3, b'f', b'o', b'o', 3, b'b', b'a', b'r'])]);
        assert_eq!(Beam::parse(short).unwrap().atoms().unwrap(), ["foo", "bar"]);
    }

    #[test]
    fn decodes_compact_lengths() {
        // 300 = 0b1_0010_1100: ((300 >> 3) & 0xE0) | 0x08 = 0x28, then 300 & 0xFF.
        let mut reader = Reader::new(&[0x28, 0x2C, 0x70, 0x18, 0x01, 0x00], "test");
        assert_eq!(reader.compact_u().unwrap(), 300);
        assert_eq!(reader.compact_u().unwrap(), 7);
        assert_eq!(reader.compact_u().unwrap(), 256);
        assert!(Reader::new(&[0x01], "test").compact_u().is_err());
    }

    #[test]
    fn strips_to_the_kept_chunks() {
        let original = container(&[
            chunk(b"AtU8", &[0, 0, 0, 1, 1, b'm']),
            chunk(b"Dbgi", b"debug info"),
            chunk(b"Code", b"code!"),
            chunk(b"Docs", b"docs"),
        ]);
        let stripped = Beam::parse(Beam::parse(original).unwrap().strip()).unwrap();
        assert_eq!(stripped.chunks.iter().map(|c| chunk_name(&c.id)).collect::<Vec<_>>(), ["AtU8", "Code"]);
        assert_eq!(stripped.chunk(b"Code"), Some(&b"code!"[..]));
    }

    #[test]
    fn rejects_malformed_containers() {
        assert!(Beam::parse(b"FOR1\0\0\0\x04BEAX".to_vec()).is_err());
        let mut truncated = container(&[chunk(b"Code", b"12345678")]);
        truncated.truncate(truncated.len() - 4);
        assert!(Beam::parse(truncated).is_err());
        let twice = container(&[chunk(b"Code", b"1"), chunk(b"Code", b"2")]);
        assert!(Beam::parse(twice).unwrap_err().to_string().contains("twice"));
    }
}
