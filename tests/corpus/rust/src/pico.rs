//! picohttpparser: a tiny HTTP request, response and header parser and a
//! chunked-body decoder. A port to Rust of picohttpparser.c
//! (h2o/picohttpparser dd573d8), Copyright (c) 2009-2014 Kazuho Oku, Tokuhiro
//! Matsuno, Daisuke Murase, Shigeo Mitsunari, MIT licence (the notice is in
//! THIRD-PARTY). The counterpart of tests/corpus/picohttpparser/pico.gx.
//!
//! Nothing is allocated: what is parsed is slices of the caller's buffer. The
//! SSE4.2 path is not ported: the C compiles it only with `-msse4.2`.

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Error {
    /// the request is not valid
    Invalid = -1,
    /// more bytes are needed
    Partial = -2,
}

/// `name` is `None` on a continuing line of a multiline header
#[derive(Clone, Copy, Default, Debug)]
pub struct Header<'a> {
    pub name: Option<&'a [u8]>,
    pub value: &'a [u8],
}

/// What of the request line has been read, on failure too
#[derive(Clone, Copy, Debug)]
pub struct Request<'a> {
    pub method: Option<&'a [u8]>,
    pub path: Option<&'a [u8]>,
    pub minor_version: i32,
}

impl Default for Request<'_> {
    fn default() -> Self {
        Self {
            method: None,
            path: None,
            minor_version: -1,
        }
    }
}

/// What of the status line has been read, on failure too
#[derive(Clone, Copy, Debug)]
pub struct Response<'a> {
    pub minor_version: i32,
    pub status: i32,
    pub msg: Option<&'a [u8]>,
}

impl Default for Response<'_> {
    fn default() -> Self {
        Self {
            minor_version: -1,
            status: 0,
            msg: None,
        }
    }
}

const TOKEN_CHAR_MAP: &[u8; 256] = b"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\
\0\x01\0\x01\x01\x01\x01\x01\0\0\x01\x01\0\x01\x01\0\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\0\0\0\0\0\0\
\0\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\0\0\0\x01\x01\
\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\x01\0\x01\0\x01\0\
\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\
\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\
\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\
\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";

const fn printable(c: u8) -> bool {
    c.wrapping_sub(32) < 95
}

const fn blank(c: u8) -> bool {
    c == b' ' || c == b'\t'
}

const fn ends_token(c: u8) -> bool {
    (c < 32 && c != b'\t') || c == 127
}

/// The buffer and the position in it
struct Cursor<'a> {
    buf: &'a [u8],
    pos: usize,
}

impl<'a> Cursor<'a> {
    const fn new(buf: &'a [u8]) -> Self {
        Self { buf, pos: 0 }
    }

    /// the byte here; at the end, the request is partial
    fn peek(&self) -> Result<u8, Error> {
        self.buf.get(self.pos).copied().ok_or(Error::Partial)
    }

    fn left(&self) -> usize {
        self.buf.len() - self.pos
    }

    fn expect(&mut self, ch: u8) -> Result<(), Error> {
        let c = self.peek()?;
        self.pos += 1;
        if c == ch {
            Ok(())
        } else {
            Err(Error::Invalid)
        }
    }

    /// CR LF or LF here, consumed; false if neither starts here
    fn eol(&mut self) -> Result<bool, Error> {
        match self.peek()? {
            b'\r' => {
                self.pos += 1;
                self.expect(b'\n')?;
            }
            b'\n' => self.pos += 1,
            _ => return Ok(false),
        }
        Ok(true)
    }

    /// past the byte here and any further `ch`
    fn skip_all(&mut self, ch: u8) -> Result<(), Error> {
        loop {
            self.pos += 1;
            if self.peek()? != ch {
                return Ok(());
            }
        }
    }

    /// up to the next space
    fn advance_token(&mut self) -> Result<&'a [u8], Error> {
        let start = self.pos;
        loop {
            let c = self.peek()?;
            if c == b' ' {
                break;
            }
            if !printable(c) && (c < 32 || c == 127) {
                return Err(Error::Invalid);
            }
            self.pos += 1;
        }
        Ok(&self.buf[start..self.pos])
    }

    /// the rest of the line, its end consumed
    fn token_to_eol(&mut self) -> Result<&'a [u8], Error> {
        let start = self.pos;
        let mut found = false;
        // find non-printable char within the next 8 bytes, this is the hottest code
        while !found && self.left() >= 8 {
            let chunk: &[u8; 8] = self.buf[self.pos..]
                .first_chunk()
                .expect("8 bytes are left");
            let Some(i) = chunk.iter().position(|&c| !printable(c)) else {
                self.pos += 8;
                continue;
            };
            self.pos += i;
            if ends_token(chunk[i]) {
                found = true;
            } else {
                self.pos += 1;
            }
        }
        if !found {
            loop {
                let c = self.peek()?;
                if !printable(c) && ends_token(c) {
                    break;
                }
                self.pos += 1;
            }
        }
        let end = self.pos;
        if !self.eol()? {
            return Err(Error::Invalid);
        }
        Ok(&self.buf[start..end])
    }

    /// a token that ends at `next`
    fn token(&mut self, next: u8) -> Result<&'a [u8], Error> {
        let start = self.pos;
        loop {
            let c = self.peek()?;
            if c == next {
                break;
            }
            if TOKEN_CHAR_MAP[usize::from(c)] == 0 {
                return Err(Error::Invalid);
            }
            self.pos += 1;
        }
        Ok(&self.buf[start..self.pos])
    }

    /// one digit in `lo..=hi`; there must be a byte here
    fn digit(&mut self, lo: u8, hi: u8) -> Result<i32, Error> {
        let c = self.buf[self.pos];
        self.pos += 1;
        if c < lo || hi < c {
            return Err(Error::Invalid);
        }
        Ok(i32::from(c) - i32::from(b'0'))
    }

    fn http_version(&mut self) -> Result<i32, Error> {
        // we want at least [HTTP/1.<two chars>] to try to parse
        if self.left() < 9 {
            return Err(Error::Partial);
        }
        for &ch in b"HTTP/1." {
            self.expect(ch)?;
        }
        self.digit(b'0', b'9')
    }

    fn headers(
        &mut self,
        headers: &mut [Header<'a>],
        num_headers: &mut usize,
    ) -> Result<usize, Error> {
        while !self.eol()? {
            let first = self.peek()?;
            let more = *num_headers != 0;
            let header = headers.get_mut(*num_headers).ok_or(Error::Invalid)?;
            if more && blank(first) {
                header.name = None;
            } else {
                // parsing name, but do not discard SP before colon, see
                // http://www.mozilla.org/security/announce/2006/mfsa2006-33.html
                let name = self.token(b':')?;
                header.name = Some(name);
                if name.is_empty() {
                    return Err(Error::Invalid);
                }
                self.pos += 1;
                while blank(self.peek()?) {
                    self.pos += 1;
                }
            }
            let value = self.token_to_eol()?;
            // remove trailing SPs and HTABs
            let end = value.iter().rposition(|&c| !blank(c)).map_or(0, |i| i + 1);
            header.value = &value[..end];
            *num_headers += 1;
        }
        Ok(self.pos)
    }
}

fn is_complete(buf: &[u8], last_len: usize) -> Result<(), Error> {
    let mut c = Cursor::new(buf);
    c.pos = last_len.saturating_sub(3);
    let mut lines = 0;
    while lines < 2 {
        if c.eol()? {
            lines += 1;
        } else {
            c.pos += 1;
            lines = 0;
        }
    }
    Ok(())
}

/// Returns the number of bytes consumed. `num_headers` is set to the number
/// of `headers` filled in, on failure too.
///
/// # Errors
/// [`Error::Partial`] if the request is incomplete, [`Error::Invalid`] if it
/// is not a request or has more headers than there is room for.
pub fn parse_request<'a>(
    buf: &'a [u8],
    req: &mut Request<'a>,
    headers: &mut [Header<'a>],
    num_headers: &mut usize,
    last_len: usize,
) -> Result<usize, Error> {
    *req = Request::default();
    *num_headers = 0;
    // if last_len != 0, check if the request is complete (a fast countermeasure
    // against slowloris)
    if last_len != 0 {
        is_complete(buf, last_len)?;
    }
    let mut c = Cursor::new(buf);
    // skip first empty line (some clients add CRLF after POST content)
    c.eol()?;
    // parse request line
    let method = c.token(b' ')?;
    req.method = Some(method);
    c.skip_all(b' ')?;
    let path = c.advance_token()?;
    req.path = Some(path);
    c.skip_all(b' ')?;
    if method.is_empty() || path.is_empty() {
        return Err(Error::Invalid);
    }
    req.minor_version = c.http_version()?;
    if !c.eol()? {
        return Err(Error::Invalid);
    }
    c.headers(headers, num_headers)
}

/// As [`parse_request`], for a response.
///
/// # Errors
/// As [`parse_request`].
pub fn parse_response<'a>(
    buf: &'a [u8],
    resp: &mut Response<'a>,
    headers: &mut [Header<'a>],
    num_headers: &mut usize,
    last_len: usize,
) -> Result<usize, Error> {
    *resp = Response::default();
    *num_headers = 0;
    if last_len != 0 {
        is_complete(buf, last_len)?;
    }
    let mut c = Cursor::new(buf);
    // parse "HTTP/1.x"
    resp.minor_version = c.http_version()?;
    // skip space
    if buf[c.pos] != b' ' {
        return Err(Error::Invalid);
    }
    c.skip_all(b' ')?;
    // parse status code, we want at least [:digit:][:digit:][:digit:]<other char> to try to parse
    if c.left() < 4 {
        return Err(Error::Partial);
    }
    resp.status = 100 * c.digit(b'1', b'5')?;
    resp.status += 10 * c.digit(b'0', b'9')?;
    resp.status += c.digit(b'0', b'9')?;
    // get message including preceding space
    let mut msg = c.token_to_eol()?;
    resp.msg = Some(msg);
    match msg.first() {
        None => {}
        Some(b' ') => {
            // remove preceding space
            while let [b' ', rest @ ..] = msg {
                msg = rest;
            }
            resp.msg = Some(msg);
        }
        // garbage found after status code
        Some(_) => return Err(Error::Invalid),
    }
    c.headers(headers, num_headers)
}

/// As [`parse_request`], for a header block alone.
///
/// # Errors
/// As [`parse_request`].
pub fn parse_headers<'a>(
    buf: &'a [u8],
    headers: &mut [Header<'a>],
    num_headers: &mut usize,
    last_len: usize,
) -> Result<usize, Error> {
    *num_headers = 0;
    if last_len != 0 {
        is_complete(buf, last_len)?;
    }
    Cursor::new(buf).headers(headers, num_headers)
}

#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub enum State {
    #[default]
    Size = 0,
    Ext = 1,
    HeaderLf = 2,
    Data = 3,
    DataCr = 4,
    DataLf = 5,
    TrailerHead = 6,
    TrailerMiddle = 7,
}

/// Should be default before the start
#[derive(Clone, Copy, Default, Debug)]
pub struct Decoder {
    pub bytes_left_in_chunk: u64,
    /// if trailing headers should be consumed
    pub consume_trailer: bool,
    pub hex_count: usize,
    pub state: State,
    pub total_read: u64,
    pub total_overhead: u64,
}

fn decode_hex(c: u8) -> Option<u8> {
    match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'A'..=b'F' => Some(c - b'A' + 10),
        b'a'..=b'f' => Some(c - b'a' + 10),
        _ => None,
    }
}

/// Where the decoder is in the input and the output, both in the same buffer
#[derive(Default)]
struct Places {
    dst: usize,
    src: usize,
}

impl Decoder {
    /// The state machine, until it needs more input ([`Error::Partial`]),
    /// ends or fails
    fn run(&mut self, buf: &mut [u8], at: &mut Places) -> Result<(), Error> {
        let next = |at: &Places, buf: &[u8]| buf.get(at.src).copied().ok_or(Error::Partial);
        loop {
            match self.state {
                State::Size => {
                    loop {
                        let c = next(at, buf)?;
                        let Some(v) = decode_hex(c) else {
                            // the only characters that may appear after the chunk size are BWS, semicolon, or CRLF
                            if self.hex_count == 0
                                || !matches!(c, b' ' | b'\t' | b';' | b'\n' | b'\r')
                            {
                                return Err(Error::Invalid);
                            }
                            break;
                        };
                        if self.hex_count == 16 {
                            return Err(Error::Invalid);
                        }
                        self.bytes_left_in_chunk = self.bytes_left_in_chunk * 16 + u64::from(v);
                        self.hex_count += 1;
                        at.src += 1;
                    }
                    self.hex_count = 0;
                    self.state = State::Ext;
                }
                State::Ext => {
                    // RFC 7230 A.2 "Line folding in chunk extensions is disallowed"
                    loop {
                        match next(at, buf)? {
                            b'\r' => break,
                            b'\n' => return Err(Error::Invalid),
                            _ => at.src += 1,
                        }
                    }
                    at.src += 1;
                    self.state = State::HeaderLf;
                }
                State::HeaderLf => {
                    if next(at, buf)? != b'\n' {
                        return Err(Error::Invalid);
                    }
                    at.src += 1;
                    if self.bytes_left_in_chunk != 0 {
                        self.state = State::Data;
                    } else if self.consume_trailer {
                        self.state = State::TrailerHead;
                    } else {
                        return Ok(());
                    }
                }
                State::Data => {
                    let avail = buf.len() - at.src;
                    let n = usize::try_from(self.bytes_left_in_chunk)
                        .map_or(avail, |left| left.min(avail));
                    let partial = (avail as u64) < self.bytes_left_in_chunk;
                    if at.dst != at.src {
                        buf.copy_within(at.src..at.src + n, at.dst);
                    }
                    at.src += n;
                    at.dst += n;
                    self.bytes_left_in_chunk -= n as u64;
                    if partial {
                        return Err(Error::Partial);
                    }
                    self.state = State::DataCr;
                }
                State::DataCr => {
                    if next(at, buf)? != b'\r' {
                        return Err(Error::Invalid);
                    }
                    at.src += 1;
                    self.state = State::DataLf;
                }
                State::DataLf => {
                    if next(at, buf)? != b'\n' {
                        return Err(Error::Invalid);
                    }
                    at.src += 1;
                    self.state = State::Size;
                }
                State::TrailerHead => {
                    while next(at, buf)? == b'\r' {
                        at.src += 1;
                    }
                    at.src += 1;
                    if buf[at.src - 1] == b'\n' {
                        return Ok(());
                    }
                    self.state = State::TrailerMiddle;
                }
                State::TrailerMiddle => {
                    while next(at, buf)? != b'\n' {
                        at.src += 1;
                    }
                    at.src += 1;
                    self.state = State::TrailerHead;
                }
            }
        }
    }

    /// Rewrites `buf` removing the chunked-encoding headers. Returns the length
    /// of the decoded data now at the start of `buf` and, once the end is
    /// found, the number of bytes left undecoded, which follow it.
    pub fn decode(&mut self, buf: &mut [u8]) -> (usize, Result<usize, Error>) {
        let len = buf.len();
        self.total_read += len as u64;
        let mut at = Places::default();
        let mut ret = self.run(buf, &mut at).map(|()| len - at.src);
        if at.dst != at.src {
            buf.copy_within(at.src.., at.dst);
        }
        // if incomplete but the overhead of the chunked encoding is >=100KB and >80%, signal an error
        if ret == Err(Error::Partial) {
            self.total_overhead += (len - at.dst) as u64;
            if self.total_overhead >= 102_400
                && self.total_read - self.total_overhead < self.total_read / 4
            {
                ret = Err(Error::Invalid);
            }
        }
        (at.dst, ret)
    }

    #[must_use]
    pub fn is_in_data(&self) -> bool {
        self.state == State::Data
    }
}
