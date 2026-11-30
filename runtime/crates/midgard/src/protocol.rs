//! The `midgard.bytes.v1` frames (RFD0002), with `Midgard.Protocol`'s limits:
//!
//! ```text
//! request:  <<1, method:8, path:16, query:16, headers:8, body:16,
//!             method, path, query, [<<name:8, value:16, name, value>>], body>>
//! response: <<2, status:16, size:16, body:size>>
//! ```

pub const MAX_FRAME: usize = 65_536;
pub const MAX_METHOD: usize = 16;
pub const MAX_PATH: usize = 2_048;
pub const MAX_QUERY: usize = 2_048;
pub const MAX_BODY: usize = 32_768;
pub const MAX_HEADERS: usize = 32;
pub const MAX_HEADER_BYTES: usize = 8_192;
pub const MAX_HEADER_NAME: usize = 128;
pub const MAX_HEADER_VALUE: usize = 4_096;

#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum FrameError {
    #[error("the method must be 1-16 uppercase letters")]
    Method,
    #[error("the path must start with / and be at most 2048 bytes")]
    Path,
    #[error("the query string must be at most 2048 bytes")]
    Query,
    #[error("the body must be at most 32 KiB")]
    Body,
    #[error("at most 32 headers")]
    HeaderCount,
    #[error("header {0:?} has a name outside a-z, 0-9 and -, or is too long")]
    HeaderName(String),
    #[error("header {0:?} has a value over 4096 bytes or with CR/LF")]
    HeaderValue(String),
    #[error("headers must total at most 8192 bytes")]
    HeaderBytes,
    #[error("the worker returned a malformed response frame")]
    Response,
}

pub struct Request<'a> {
    pub method: &'a str,
    pub path: &'a str,
    pub query: &'a str,
    pub headers: Vec<(&'a str, &'a [u8])>,
    pub body: &'a [u8],
}

pub fn encode_request(request: &Request<'_>) -> Result<Vec<u8>, FrameError> {
    let Request { method, path, query, headers, body } = request;
    if method.is_empty() || method.len() > MAX_METHOD || !method.bytes().all(|b| b.is_ascii_uppercase()) {
        return Err(FrameError::Method);
    }
    if path.is_empty() || path.len() > MAX_PATH || !path.starts_with('/') {
        return Err(FrameError::Path);
    }
    if query.len() > MAX_QUERY {
        return Err(FrameError::Query);
    }
    if body.len() > MAX_BODY {
        return Err(FrameError::Body);
    }
    if headers.len() > MAX_HEADERS {
        return Err(FrameError::HeaderCount);
    }
    let mut header_bytes = 0;
    for (name, value) in headers {
        let name_ok = !name.is_empty()
            && name.len() <= MAX_HEADER_NAME
            && name.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'-');
        if !name_ok {
            return Err(FrameError::HeaderName(name.to_string()));
        }
        if value.len() > MAX_HEADER_VALUE || value.iter().any(|&b| b == b'\r' || b == b'\n') {
            return Err(FrameError::HeaderValue(name.to_string()));
        }
        header_bytes += name.len() + value.len() + 3;
        if header_bytes > MAX_HEADER_BYTES {
            return Err(FrameError::HeaderBytes);
        }
    }
    let size = 9 + method.len() + path.len() + query.len() + header_bytes + body.len();
    let mut frame = Vec::with_capacity(size);
    frame.push(1);
    frame.push(method.len() as u8);
    frame.extend_from_slice(&(path.len() as u16).to_be_bytes());
    frame.extend_from_slice(&(query.len() as u16).to_be_bytes());
    frame.push(headers.len() as u8);
    frame.extend_from_slice(&(body.len() as u16).to_be_bytes());
    frame.extend_from_slice(method.as_bytes());
    frame.extend_from_slice(path.as_bytes());
    frame.extend_from_slice(query.as_bytes());
    for (name, value) in headers {
        frame.push(name.len() as u8);
        frame.extend_from_slice(&(value.len() as u16).to_be_bytes());
        frame.extend_from_slice(name.as_bytes());
        frame.extend_from_slice(value);
    }
    frame.extend_from_slice(body);
    debug_assert_eq!(frame.len(), size);
    // The field limits above keep every frame within MAX_FRAME.
    debug_assert!(frame.len() <= MAX_FRAME);
    Ok(frame)
}

/// A response frame's status (100-599) and body.
pub fn decode_response(frame: &[u8]) -> Result<(u16, &[u8]), FrameError> {
    match frame {
        [2, s0, s1, n0, n1, body @ ..] => {
            let status = u16::from_be_bytes([*s0, *s1]);
            let size = u16::from_be_bytes([*n0, *n1]) as usize;
            if (100..=599).contains(&status) && body.len() == size {
                Ok((status, body))
            } else {
                Err(FrameError::Response)
            }
        }
        _ => Err(FrameError::Response),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn request<'a>(headers: Vec<(&'a str, &'a [u8])>, body: &'a [u8]) -> Request<'a> {
        Request { method: "POST", path: "/echo", query: "a=1", headers, body }
    }

    #[test]
    fn encodes_the_layout_midgard_protocol_decodes() {
        let frame = encode_request(&request(vec![("host", b"x"), ("accept", b"*/*")], b"hi")).unwrap();
        let mut expected = vec![1, 4, 0, 5, 0, 3, 2, 0, 2];
        expected.extend_from_slice(b"POST/echoa=1");
        expected.extend_from_slice(&[4, 0, 1]);
        expected.extend_from_slice(b"hostx");
        expected.extend_from_slice(&[6, 0, 3]);
        expected.extend_from_slice(b"accept*/*");
        expected.extend_from_slice(b"hi");
        assert_eq!(frame, expected);
    }

    #[test]
    fn enforces_the_field_limits() {
        let long_path = format!("/{}", "a".repeat(MAX_PATH));
        let cases = [
            (Request { method: "get", ..request(vec![], b"") }, FrameError::Method),
            (Request { method: "M-SEARCH", ..request(vec![], b"") }, FrameError::Method),
            (Request { path: "nope", ..request(vec![], b"") }, FrameError::Path),
            (Request { path: &long_path, ..request(vec![], b"") }, FrameError::Path),
        ];
        for (request, error) in cases {
            assert_eq!(encode_request(&request).unwrap_err(), error);
        }
        let big = vec![0; MAX_BODY + 1];
        assert_eq!(encode_request(&request(vec![], &big)).unwrap_err(), FrameError::Body);
        let many: Vec<(&str, &[u8])> = (0..33).map(|_| ("x", &b"y"[..])).collect();
        assert_eq!(encode_request(&request(many, b"")).unwrap_err(), FrameError::HeaderCount);
        assert!(matches!(encode_request(&request(vec![("X-Up", b"")], b"")), Err(FrameError::HeaderName(_))));
        assert!(matches!(encode_request(&request(vec![("x", b"a\r\nb")], b"")), Err(FrameError::HeaderValue(_))));
        let value = vec![b'v'; MAX_HEADER_VALUE];
        let heavy: Vec<(&str, &[u8])> = (0..3).map(|_| ("x", &value[..])).collect();
        assert_eq!(encode_request(&request(heavy, b"")).unwrap_err(), FrameError::HeaderBytes);
        let max_body = vec![0; MAX_BODY];
        assert!(encode_request(&request(vec![], &max_body)).is_ok());
    }

    #[test]
    fn decodes_exact_response_frames() {
        assert_eq!(decode_response(&[2, 0, 200, 0, 2, b'o', b'k']).unwrap(), (200, &b"ok"[..]));
        assert_eq!(decode_response(&[2, 1, 144, 0, 0]).unwrap(), (400, &b""[..]));
        for bad in [
            &[][..],
            &[2, 0, 200, 0, 3, b'o', b'k'],
            &[2, 0, 200, 0, 1, b'o', b'k'],
            &[2, 2, 88, 0, 0],
            &[1, 0, 200, 0, 0],
        ] {
            assert_eq!(decode_response(bad).unwrap_err(), FrameError::Response, "{bad:?}");
        }
    }
}
