//! Erlang terms: the external term format that BEAM literal and attribute
//! chunks hold, and the text form `.app` files are written in. Both parse
//! into [`Term`]; neither reads pids, ports, references or local funs, which
//! a compiled module's literals and an application file never contain.

use std::fmt;

/// How deep a term may nest. Compiled literals and `.app` files stay far
/// below this; it only keeps a malformed file from exhausting the stack.
const MAX_DEPTH: usize = 512;

#[derive(Debug, Clone, PartialEq)]
pub enum Term {
    Integer(i64),
    /// An integer too large for `i64`. Its value is never needed here.
    BigInteger,
    Float(f64),
    Atom(String),
    Tuple(Vec<Term>),
    /// A list's elements and its tail, `Nil` for a proper list.
    List(Vec<Term>, Box<Term>),
    Nil,
    /// A list of bytes (`STRING_EXT`), or a string in an `.app` file.
    Bytes(Vec<u8>),
    Binary(Vec<u8>),
    BitBinary {
        bytes: Vec<u8>,
        last_byte_bits: u8,
    },
    Map(Vec<(Term, Term)>),
    /// `fun Module:Function/Arity`.
    Export {
        module: String,
        function: String,
        arity: u8,
    },
}

impl Term {
    pub fn as_atom(&self) -> Option<&str> {
        match self {
            Term::Atom(atom) => Some(atom),
            _ => None,
        }
    }

    /// A proper list's elements; `Nil` is the empty list.
    pub fn as_list(&self) -> Option<&[Term]> {
        match self {
            Term::Nil => Some(&[]),
            Term::List(items, tail) if **tail == Term::Nil => Some(items),
            _ => None,
        }
    }

    /// Visits this term and every term inside it, outermost first.
    pub fn visit(&self, visitor: &mut impl FnMut(&Term)) {
        let mut pending = vec![self];
        while let Some(term) = pending.pop() {
            visitor(term);
            match term {
                Term::Tuple(items) => pending.extend(items.iter().rev()),
                Term::List(items, tail) => {
                    pending.push(tail);
                    pending.extend(items.iter().rev());
                }
                Term::Map(pairs) => {
                    for (key, value) in pairs.iter().rev() {
                        pending.push(value);
                        pending.push(key);
                    }
                }
                _ => {}
            }
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("{message} at byte {offset}")]
pub struct TermError {
    pub offset: usize,
    pub message: String,
}

// ------------------------------------------------------------ external format

const VERSION: u8 = 131;
const NEW_FLOAT_EXT: u8 = 70;
const BIT_BINARY_EXT: u8 = 77;
const SMALL_INTEGER_EXT: u8 = 97;
const INTEGER_EXT: u8 = 98;
const FLOAT_EXT: u8 = 99;
const ATOM_EXT: u8 = 100;
const SMALL_TUPLE_EXT: u8 = 104;
const LARGE_TUPLE_EXT: u8 = 105;
const NIL_EXT: u8 = 106;
const STRING_EXT: u8 = 107;
const LIST_EXT: u8 = 108;
const BINARY_EXT: u8 = 109;
const SMALL_BIG_EXT: u8 = 110;
const LARGE_BIG_EXT: u8 = 111;
const EXPORT_EXT: u8 = 113;
const SMALL_ATOM_EXT: u8 = 115;
const MAP_EXT: u8 = 116;
const ATOM_UTF8_EXT: u8 = 118;
const SMALL_ATOM_UTF8_EXT: u8 = 119;

/// Decodes one term in the external format, version byte included, and
/// requires that it fills `bytes`.
pub fn decode(bytes: &[u8]) -> Result<Term, TermError> {
    let mut decoder = Decoder { bytes, offset: 0 };
    if decoder.u8()? != VERSION {
        return Err(decoder.error_at(0, "not an external term (expected version 131)"));
    }
    let term = decoder.term(0)?;
    if decoder.offset != bytes.len() {
        return Err(decoder.error("trailing bytes after the term"));
    }
    Ok(term)
}

struct Decoder<'a> {
    bytes: &'a [u8],
    offset: usize,
}

impl<'a> Decoder<'a> {
    fn error(&self, message: impl Into<String>) -> TermError {
        self.error_at(self.offset, message)
    }

    fn error_at(&self, offset: usize, message: impl Into<String>) -> TermError {
        TermError { offset, message: message.into() }
    }

    fn take(&mut self, count: usize) -> Result<&'a [u8], TermError> {
        let end = self.offset.checked_add(count).filter(|&end| end <= self.bytes.len());
        let end = end.ok_or_else(|| self.error("truncated term"))?;
        let slice = &self.bytes[self.offset..end];
        self.offset = end;
        Ok(slice)
    }

    fn u8(&mut self) -> Result<u8, TermError> {
        Ok(self.take(1)?[0])
    }

    fn u16(&mut self) -> Result<usize, TermError> {
        Ok(u16::from_be_bytes(self.take(2)?.try_into().unwrap()) as usize)
    }

    fn u32(&mut self) -> Result<usize, TermError> {
        Ok(u32::from_be_bytes(self.take(4)?.try_into().unwrap()) as usize)
    }

    /// A count of items that each take at least one byte, so a corrupt count
    /// can't make us reserve more memory than the input could describe.
    fn count(&mut self, count: usize) -> Result<usize, TermError> {
        if count > self.bytes.len() - self.offset {
            return Err(self.error("count exceeds the remaining bytes"));
        }
        Ok(count)
    }

    fn atom_text(&mut self, length: usize, latin1: bool) -> Result<String, TermError> {
        let start = self.offset;
        let bytes = self.take(length)?;
        if latin1 {
            return Ok(bytes.iter().map(|&b| b as char).collect());
        }
        String::from_utf8(bytes.to_vec()).map_err(|_| self.error_at(start, "atom is not UTF-8"))
    }

    fn atom(&mut self, depth: usize) -> Result<String, TermError> {
        let start = self.offset;
        match self.term(depth + 1)? {
            Term::Atom(atom) => Ok(atom),
            _ => Err(self.error_at(start, "expected an atom")),
        }
    }

    fn term(&mut self, depth: usize) -> Result<Term, TermError> {
        if depth > MAX_DEPTH {
            return Err(self.error("term nests too deeply"));
        }
        let start = self.offset;
        let tag = self.u8()?;
        Ok(match tag {
            SMALL_INTEGER_EXT => Term::Integer(self.u8()? as i64),
            INTEGER_EXT => Term::Integer(i32::from_be_bytes(self.take(4)?.try_into().unwrap()) as i64),
            NEW_FLOAT_EXT => Term::Float(f64::from_be_bytes(self.take(8)?.try_into().unwrap())),
            FLOAT_EXT => {
                let text = self.take(31)?;
                let text = std::str::from_utf8(text).unwrap_or("").trim_end_matches('\0');
                Term::Float(text.trim().parse().map_err(|_| self.error_at(start, "invalid float"))?)
            }
            ATOM_EXT => {
                let length = self.u16()?;
                Term::Atom(self.atom_text(length, true)?)
            }
            SMALL_ATOM_EXT => {
                let length = self.u8()? as usize;
                Term::Atom(self.atom_text(length, true)?)
            }
            ATOM_UTF8_EXT => {
                let length = self.u16()?;
                Term::Atom(self.atom_text(length, false)?)
            }
            SMALL_ATOM_UTF8_EXT => {
                let length = self.u8()? as usize;
                Term::Atom(self.atom_text(length, false)?)
            }
            SMALL_TUPLE_EXT | LARGE_TUPLE_EXT => {
                let arity = if tag == SMALL_TUPLE_EXT { self.u8()? as usize } else { self.u32()? };
                let arity = self.count(arity)?;
                let mut items = Vec::with_capacity(arity);
                for _ in 0..arity {
                    items.push(self.term(depth + 1)?);
                }
                Term::Tuple(items)
            }
            NIL_EXT => Term::Nil,
            STRING_EXT => {
                let length = self.u16()?;
                Term::Bytes(self.take(length)?.to_vec())
            }
            LIST_EXT => {
                let length = self.u32()?;
                let length = self.count(length)?;
                let mut items = Vec::with_capacity(length);
                for _ in 0..length {
                    items.push(self.term(depth + 1)?);
                }
                let tail = self.term(depth + 1)?;
                Term::List(items, Box::new(tail))
            }
            BINARY_EXT => {
                let length = self.u32()?;
                Term::Binary(self.take(length)?.to_vec())
            }
            BIT_BINARY_EXT => {
                let length = self.u32()?;
                let last_byte_bits = self.u8()?;
                if !(1..=8).contains(&last_byte_bits) || length == 0 {
                    return Err(self.error_at(start, "invalid bitstring"));
                }
                Term::BitBinary { bytes: self.take(length)?.to_vec(), last_byte_bits }
            }
            SMALL_BIG_EXT | LARGE_BIG_EXT => {
                let digits = if tag == SMALL_BIG_EXT { self.u8()? as usize } else { self.u32()? };
                let sign = self.u8()?;
                let bytes = self.take(digits)?;
                if sign > 1 {
                    return Err(self.error_at(start, "invalid integer sign"));
                }
                // Little-endian magnitude; fold it into an i64 when it fits.
                let magnitude = bytes
                    .iter()
                    .rev()
                    .try_fold(0u64, |value, &byte| value.checked_mul(256).and_then(|v| v.checked_add(byte as u64)));
                match magnitude.and_then(|m| i64::try_from(m).ok()) {
                    Some(value) if sign == 0 => Term::Integer(value),
                    Some(value) => Term::Integer(-value),
                    None => Term::BigInteger,
                }
            }
            MAP_EXT => {
                let pairs = self.u32()?;
                let pairs = self.count(pairs)?;
                let mut entries = Vec::with_capacity(pairs);
                for _ in 0..pairs {
                    let key = self.term(depth + 1)?;
                    let value = self.term(depth + 1)?;
                    entries.push((key, value));
                }
                Term::Map(entries)
            }
            EXPORT_EXT => {
                let module = self.atom(depth)?;
                let function = self.atom(depth)?;
                let arity_at = self.offset;
                let arity = match self.term(depth + 1)? {
                    Term::Integer(arity) if (0..=255).contains(&arity) => arity as u8,
                    _ => return Err(self.error_at(arity_at, "invalid export arity")),
                };
                Term::Export { module, function, arity }
            }
            other => return Err(self.error_at(start, format!("unsupported term tag {other}"))),
        })
    }
}

// ------------------------------------------------------------------ text form

/// Parses one term written as Erlang text and ended by a full stop, as
/// `.app` and `.app.src` files are. Strings become [`Term::Bytes`] (UTF-8).
pub fn parse_text(text: &str) -> Result<Term, TermError> {
    let mut parser = TextParser { text: text.as_bytes(), offset: 0 };
    let term = parser.term(0)?;
    parser.skip_blank();
    if parser.peek() != Some(b'.') {
        return Err(parser.error("expected a full stop after the term"));
    }
    parser.offset += 1;
    parser.skip_blank();
    if parser.offset != parser.text.len() {
        return Err(parser.error("expected nothing after the full stop"));
    }
    Ok(term)
}

struct TextParser<'a> {
    text: &'a [u8],
    offset: usize,
}

impl TextParser<'_> {
    fn error(&self, message: impl Into<String>) -> TermError {
        TermError { offset: self.offset, message: message.into() }
    }

    fn peek(&self) -> Option<u8> {
        self.text.get(self.offset).copied()
    }

    fn skip_blank(&mut self) {
        while let Some(byte) = self.peek() {
            match byte {
                b' ' | b'\t' | b'\r' | b'\n' => self.offset += 1,
                b'%' => {
                    while self.peek().is_some_and(|b| b != b'\n') {
                        self.offset += 1;
                    }
                }
                _ => break,
            }
        }
    }

    fn expect(&mut self, byte: u8) -> Result<(), TermError> {
        self.skip_blank();
        if self.peek() == Some(byte) {
            self.offset += 1;
            Ok(())
        } else {
            Err(self.error(format!("expected {:?}", byte as char)))
        }
    }

    fn term(&mut self, depth: usize) -> Result<Term, TermError> {
        if depth > MAX_DEPTH {
            return Err(self.error("term nests too deeply"));
        }
        self.skip_blank();
        match self.peek() {
            Some(b'{') => {
                self.offset += 1;
                Ok(Term::Tuple(self.sequence(b'}', depth)?.0))
            }
            Some(b'[') => {
                self.offset += 1;
                let (items, tail) = self.sequence(b']', depth)?;
                Ok(match (items.is_empty(), tail) {
                    (true, None) => Term::Nil,
                    (_, tail) => Term::List(items, Box::new(tail.unwrap_or(Term::Nil))),
                })
            }
            Some(b'"') => Ok(Term::Bytes(self.quoted(b'"')?)),
            Some(b'\'') => {
                let bytes = self.quoted(b'\'')?;
                String::from_utf8(bytes).map(Term::Atom).map_err(|_| self.error("atom is not UTF-8"))
            }
            Some(b'<') => self.binary(),
            Some(byte) if byte.is_ascii_lowercase() => {
                let start = self.offset;
                while self.peek().is_some_and(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'@') {
                    self.offset += 1;
                }
                Ok(Term::Atom(String::from_utf8(self.text[start..self.offset].to_vec()).unwrap()))
            }
            Some(byte) if byte.is_ascii_digit() || byte == b'-' => self.number(),
            Some(_) => Err(self.error("unexpected character")),
            None => Err(self.error("unexpected end of input")),
        }
    }

    /// Comma-separated terms up to `close`, with an optional `| Tail` in lists.
    fn sequence(&mut self, close: u8, depth: usize) -> Result<(Vec<Term>, Option<Term>), TermError> {
        let mut items = Vec::new();
        self.skip_blank();
        if self.peek() == Some(close) {
            self.offset += 1;
            return Ok((items, None));
        }
        loop {
            items.push(self.term(depth + 1)?);
            self.skip_blank();
            match self.peek() {
                Some(b',') => self.offset += 1,
                Some(b'|') if close == b']' => {
                    self.offset += 1;
                    let tail = self.term(depth + 1)?;
                    self.expect(close)?;
                    return Ok((items, Some(tail)));
                }
                Some(byte) if byte == close => {
                    self.offset += 1;
                    return Ok((items, None));
                }
                _ => return Err(self.error(format!("expected ',' or {:?}", close as char))),
            }
        }
    }

    fn quoted(&mut self, quote: u8) -> Result<Vec<u8>, TermError> {
        self.offset += 1;
        let mut bytes = Vec::new();
        loop {
            match self.peek() {
                None => return Err(self.error("unterminated quote")),
                Some(byte) if byte == quote => {
                    self.offset += 1;
                    return Ok(bytes);
                }
                Some(b'\\') => {
                    self.offset += 1;
                    let escaped = self.peek().ok_or_else(|| self.error("unterminated escape"))?;
                    self.offset += 1;
                    bytes.push(match escaped {
                        b'n' => b'\n',
                        b't' => b'\t',
                        b'r' => b'\r',
                        b's' => b' ',
                        b'e' => 0x1b,
                        b'b' => 0x08,
                        b'f' => 0x0c,
                        b'v' => 0x0b,
                        b'd' => 0x7f,
                        other => other,
                    });
                }
                Some(byte) => {
                    self.offset += 1;
                    bytes.push(byte);
                }
            }
        }
    }

    /// `<<"text">>` or `<<>>`, the binaries `.app` files may hold.
    fn binary(&mut self) -> Result<Term, TermError> {
        if !self.text[self.offset..].starts_with(b"<<") {
            return Err(self.error("unexpected character"));
        }
        self.offset += 2;
        self.skip_blank();
        let bytes = if self.peek() == Some(b'"') { self.quoted(b'"')? } else { Vec::new() };
        self.skip_blank();
        if !self.text[self.offset..].starts_with(b">>") {
            return Err(self.error("only <<\"text\">> binaries are supported"));
        }
        self.offset += 2;
        Ok(Term::Binary(bytes))
    }

    fn number(&mut self) -> Result<Term, TermError> {
        let start = self.offset;
        if self.peek() == Some(b'-') {
            self.offset += 1;
        }
        while self.peek().is_some_and(|b| b.is_ascii_alphanumeric() || b == b'#' || b == b'.' || b == b'_') {
            // A full stop followed by blank or end ends the term, not the number.
            if self.peek() == Some(b'.') && !self.text.get(self.offset + 1).is_some_and(u8::is_ascii_digit) {
                break;
            }
            self.offset += 1;
        }
        let text = std::str::from_utf8(&self.text[start..self.offset]).unwrap().replace('_', "");
        if let Some((base, digits)) = text.split_once('#') {
            let negative = base.starts_with('-');
            let base: u32 = base.trim_start_matches('-').parse().map_err(|_| self.error("invalid number"))?;
            let value = i64::from_str_radix(digits, base).map_err(|_| self.error("invalid number"))?;
            return Ok(Term::Integer(if negative { -value } else { value }));
        }
        if text.contains('.') {
            return text.parse().map(Term::Float).map_err(|_| self.error("invalid number"));
        }
        match text.parse::<i64>() {
            Ok(value) => Ok(Term::Integer(value)),
            Err(_) if text.trim_start_matches('-').bytes().all(|b| b.is_ascii_digit()) => Ok(Term::BigInteger),
            Err(_) => Err(self.error("invalid number")),
        }
    }
}

impl fmt::Display for Term {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Term::Integer(value) => write!(f, "{value}"),
            Term::BigInteger => write!(f, "<bignum>"),
            Term::Float(value) => write!(f, "{value}"),
            Term::Atom(atom) => write!(f, "{atom}"),
            Term::Nil => write!(f, "[]"),
            Term::Bytes(bytes) => write!(f, "{:?}", String::from_utf8_lossy(bytes)),
            Term::Binary(bytes) => write!(f, "<<{:?}>>", String::from_utf8_lossy(bytes)),
            Term::BitBinary { .. } => write!(f, "<<bitstring>>"),
            Term::Export { module, function, arity } => write!(f, "fun {module}:{function}/{arity}"),
            Term::Tuple(items) => {
                write!(f, "{{")?;
                for (index, item) in items.iter().enumerate() {
                    if index > 0 {
                        write!(f, ",")?;
                    }
                    write!(f, "{item}")?;
                }
                write!(f, "}}")
            }
            Term::List(items, tail) => {
                write!(f, "[")?;
                for (index, item) in items.iter().enumerate() {
                    if index > 0 {
                        write!(f, ",")?;
                    }
                    write!(f, "{item}")?;
                }
                if **tail != Term::Nil {
                    write!(f, "|{tail}")?;
                }
                write!(f, "]")
            }
            Term::Map(pairs) => {
                write!(f, "#{{")?;
                for (index, (key, value)) in pairs.iter().enumerate() {
                    if index > 0 {
                        write!(f, ",")?;
                    }
                    write!(f, "{key}=>{value}")?;
                }
                write!(f, "}}")
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decodes_external_terms() {
        // term_to_binary({ok, [1, 300, -5], <<"hi">>, fun lists:map/2, #{a => 2.5}, 18446744073709551616})
        let bytes = [
            131, 104, 6, 119, 2, b'o', b'k', 108, 0, 0, 0, 3, 97, 1, 98, 0, 0, 1, 44, 98, 255, 255, 255, 251, 106, 109,
            0, 0, 0, 2, b'h', b'i', 113, 119, 5, b'l', b'i', b's', b't', b's', 119, 3, b'm', b'a', b'p', 97, 2, 116, 0,
            0, 0, 1, 119, 1, b'a', 70, 64, 4, 0, 0, 0, 0, 0, 0, 110, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
        ];
        let term = decode(&bytes).unwrap();
        assert_eq!(term.to_string(), "{ok,[1,300,-5],<<\"hi\">>,fun lists:map/2,#{a=>2.5},<bignum>}");
        let mut exports = Vec::new();
        term.visit(&mut |t| {
            if let Term::Export { module, .. } = t {
                exports.push(module.clone());
            }
        });
        assert_eq!(exports, ["lists"]);
    }

    #[test]
    fn rejects_truncated_and_trailing_bytes() {
        assert!(decode(&[131, 104, 2, 97, 1]).unwrap_err().message.contains("truncated"));
        assert!(decode(&[131, 106, 106]).unwrap_err().message.contains("trailing"));
        assert!(decode(&[130, 106]).unwrap_err().message.contains("version"));
        // A list claiming four billion elements in a handful of bytes.
        assert!(decode(&[131, 108, 255, 255, 255, 255, 106]).unwrap_err().message.contains("count"));
    }

    #[test]
    fn parses_app_files() {
        let text = r#"
            %% A comment.
            {application, 'my_app', [
                {description, "An \"app\""},
                {vsn, "1.0.0"},
                {modules, ['Elixir.MyApp', my_app_sup]},
                {applications, [kernel, stdlib]},
                {env, [{port, 8080}, {ratio, 0.5}, {mask, 16#ff}, {name, <<"x">>}, {pair, [a | b]}]}
            ]}.
        "#;
        let term = parse_text(text).unwrap();
        assert_eq!(
            term.to_string(),
            "{application,my_app,[{description,\"An \\\"app\\\"\"},{vsn,\"1.0.0\"},{modules,[Elixir.MyApp,my_app_sup]},{applications,[kernel,stdlib]},{env,[{port,8080},{ratio,0.5},{mask,255},{name,<<\"x\">>},{pair,[a|b]}]}]}"
        );
        assert!(parse_text("{application, x, []}").unwrap_err().message.contains("full stop"));
        assert!(parse_text("{application, x, [}.").is_err());
    }
}
