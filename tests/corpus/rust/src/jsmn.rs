//! jsmn: a minimalistic JSON tokenizer. A port to Rust of jsmn.h
//! (zserge/jsmn 25647e6), Copyright (c) 2010 Serge Zaitsev, MIT licence (the
//! notice is in THIRD-PARTY): it does not allocate and does not build a tree;
//! it fills a slice of tokens that the caller provides, and says how many it
//! needs. The counterpart of tests/corpus/jsmn/jsmn.gx.
//!
//! The original's two compile-time options are fields of [`Parser`]: strict
//! (`JSMN_STRICT`) and `parent_links` (`JSMN_PARENT_LINKS`).

#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub enum Kind {
    #[default]
    Undefined = 0,
    Object = 1,
    Array = 2,
    String = 4,
    Primitive = 8,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Error {
    /// not enough tokens were provided
    NoMemory = -1,
    /// an invalid character in the text
    Invalid = -2,
    /// the text is not a full JSON packet, more bytes expected
    Partial = -3,
}

/// A token not (yet) set: a position or a parent
pub const NONE: i32 = -1;

/// `start` and `end`: the token's place in the text; `size`: its children (a
/// key has one, its value); `parent`: with `parent_links`, else unused
#[derive(Clone, Copy, Default, Debug)]
pub struct Token {
    pub kind: Kind,
    pub start: i32,
    pub end: i32,
    pub size: i32,
    pub parent: i32,
}

impl Token {
    fn is_open(&self) -> bool {
        self.start != NONE && self.end == NONE
    }

    fn is_container(&self) -> bool {
        matches!(self.kind, Kind::Object | Kind::Array)
    }
}

/// A position in the text as a token holds it (the original's `int`)
#[allow(clippy::cast_possible_truncation, clippy::cast_possible_wrap)]
fn offset(i: usize) -> i32 {
    i as i32
}

/// A parent link as an index
fn link(i: i32) -> Option<usize> {
    usize::try_from(i).ok()
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Parser {
    /// offset in the text
    pub pos: usize,
    /// next token to allocate
    pub next: usize,
    /// superior token, e.g. the enclosing object or array
    pub superior: Option<usize>,
    pub strict: bool,
    pub parent_links: bool,
}

impl Parser {
    #[must_use]
    pub fn new(strict: bool, parent_links: bool) -> Self {
        Self {
            strict,
            parent_links,
            ..Self::default()
        }
    }

    /// A fresh token of the slice
    fn alloc(&mut self, tokens: &mut [Token]) -> Option<usize> {
        let i = self.next;
        *tokens.get_mut(i)? = Token {
            start: NONE,
            end: NONE,
            parent: NONE,
            ..Token::default()
        };
        self.next += 1;
        Some(i)
    }

    /// Fills a new token for the text `start..end`; if there is no room, the
    /// parser goes back to `back`
    fn leaf(
        &mut self,
        tokens: &mut [Token],
        kind: Kind,
        start: usize,
        end: usize,
        back: usize,
    ) -> Result<(), Error> {
        let Some(i) = self.alloc(tokens) else {
            self.pos = back;
            return Err(Error::NoMemory);
        };
        let token = &mut tokens[i];
        token.kind = kind;
        token.start = offset(start);
        token.end = offset(end);
        if self.parent_links {
            token.parent = self.superior.map_or(NONE, offset);
        }
        Ok(())
    }

    /// The next token as a JSON primitive
    fn primitive(&mut self, js: &[u8], tokens: Option<&mut [Token]>) -> Result<(), Error> {
        let start = self.pos;
        let mut found = false;
        while let Some(&c) = js.get(self.pos).filter(|&&c| c != 0) {
            // in strict mode a primitive must be followed by "," "}" or "]"
            if matches!(c, b'\t' | b'\r' | b'\n' | b' ' | b',' | b']' | b'}')
                || (!self.strict && c == b':')
            {
                found = true;
                break;
            }
            if !(32..127).contains(&c) {
                self.pos = start;
                return Err(Error::Invalid);
            }
            self.pos += 1;
        }
        if !found && self.strict {
            self.pos = start;
            return Err(Error::Partial);
        }
        if let Some(tokens) = tokens {
            self.leaf(tokens, Kind::Primitive, start, self.pos, start)?;
        }
        self.pos -= 1;
        Ok(())
    }

    /// The next token as a JSON string
    fn string(&mut self, js: &[u8], tokens: Option<&mut [Token]>) -> Result<(), Error> {
        let start = self.pos;
        // skip the starting quote
        self.pos += 1;
        while let Some(&c) = js.get(self.pos).filter(|&&c| c != 0) {
            // quote: end of string
            if c == b'"' {
                return match tokens {
                    Some(tokens) => self.leaf(tokens, Kind::String, start + 1, self.pos, start),
                    None => Ok(()),
                };
            }
            // backslash: a quoted symbol is expected
            if c == b'\\' && self.pos + 1 < js.len() {
                self.pos += 1;
                match js[self.pos] {
                    b'"' | b'/' | b'\\' | b'b' | b'f' | b'r' | b'n' | b't' => {}
                    // an escaped symbol \uXXXX
                    b'u' => {
                        self.pos += 1;
                        let mut digits = 0;
                        while let Some(&h) = js.get(self.pos).filter(|&&c| c != 0) {
                            if digits == 4 {
                                break;
                            }
                            if !h.is_ascii_hexdigit() {
                                self.pos = start;
                                return Err(Error::Invalid);
                            }
                            self.pos += 1;
                            digits += 1;
                        }
                        self.pos -= 1;
                    }
                    _ => {
                        self.pos = start;
                        return Err(Error::Invalid);
                    }
                }
            }
            self.pos += 1;
        }
        self.pos = start;
        Err(Error::Partial)
    }

    /// An object or array starts here
    fn open(&mut self, tokens: &mut [Token], kind: Kind) -> Result<(), Error> {
        let i = self.alloc(tokens).ok_or(Error::NoMemory)?;
        if let Some(s) = self.superior {
            // in strict mode an object or array can't become a key
            if self.strict && tokens[s].kind == Kind::Object {
                return Err(Error::Invalid);
            }
            tokens[s].size += 1;
            if self.parent_links {
                tokens[i].parent = offset(s);
            }
        }
        tokens[i].kind = kind;
        tokens[i].start = offset(self.pos);
        self.superior = Some(i);
        Ok(())
    }

    /// An object or array ends here
    fn close(&mut self, tokens: &mut [Token], kind: Kind) -> Result<(), Error> {
        let end = offset(self.pos + 1);
        let used = &mut tokens[..self.next];
        if self.parent_links {
            let mut i = used.len().checked_sub(1).ok_or(Error::Invalid)?;
            loop {
                let token = &mut used[i];
                if token.is_open() {
                    if token.kind != kind {
                        return Err(Error::Invalid);
                    }
                    token.end = end;
                    self.superior = link(token.parent);
                    return Ok(());
                }
                let Some(parent) = link(token.parent) else {
                    if token.kind != kind || self.superior.is_none() {
                        return Err(Error::Invalid);
                    }
                    return Ok(());
                };
                i = parent;
            }
        }
        // the last open token is the one that closes (an unmatched closing
        // bracket if there is none), the one before it is the superior again
        let i = used
            .iter()
            .rposition(Token::is_open)
            .ok_or(Error::Invalid)?;
        if used[i].kind != kind {
            return Err(Error::Invalid);
        }
        used[i].end = end;
        self.superior = used[..i].iter().rposition(Token::is_open);
        Ok(())
    }

    /// After a comma: the enclosing object or array is the superior again
    fn comma(&mut self, tokens: &[Token]) {
        let Some(s) = self.superior else { return };
        if tokens[s].is_container() {
            return;
        }
        if self.parent_links {
            self.superior = link(tokens[s].parent);
        } else if let Some(i) = tokens[..self.next]
            .iter()
            .rposition(|t| t.is_container() && t.is_open())
        {
            self.superior = Some(i);
        }
    }

    /// Parses the text and fills the tokens: the number of tokens. With no
    /// tokens (the original's `NULL`), the number that would be needed.
    ///
    /// # Errors
    /// See [`Error`].
    pub fn parse(&mut self, js: &[u8], mut tokens: Option<&mut [Token]>) -> Result<usize, Error> {
        let mut count = self.next;
        while let Some(&c) = js.get(self.pos).filter(|&&c| c != 0) {
            match c {
                b'{' | b'[' => {
                    count += 1;
                    if let Some(tokens) = tokens.as_deref_mut() {
                        let kind = if c == b'{' { Kind::Object } else { Kind::Array };
                        self.open(tokens, kind)?;
                    }
                }
                b'}' | b']' => {
                    if let Some(tokens) = tokens.as_deref_mut() {
                        let kind = if c == b'}' { Kind::Object } else { Kind::Array };
                        self.close(tokens, kind)?;
                    }
                }
                b'\t' | b'\r' | b'\n' | b' ' => {}
                b':' => self.superior = self.next.checked_sub(1),
                b',' => {
                    if let Some(tokens) = tokens.as_deref() {
                        self.comma(tokens);
                    }
                }
                _ => {
                    if c == b'"' {
                        self.string(js, tokens.as_deref_mut())?;
                    } else {
                        if self.strict {
                            // in strict mode primitives are numbers and
                            // booleans, and they must not be keys
                            if !matches!(c, b'-' | b'0'..=b'9' | b't' | b'f' | b'n') {
                                return Err(Error::Invalid);
                            }
                            if let (Some(tokens), Some(s)) = (tokens.as_deref(), self.superior) {
                                let sup = &tokens[s];
                                if sup.kind == Kind::Object
                                    || (sup.kind == Kind::String && sup.size != 0)
                                {
                                    return Err(Error::Invalid);
                                }
                            }
                        }
                        // in non-strict mode every unquoted value is a primitive
                        self.primitive(js, tokens.as_deref_mut())?;
                    }
                    count += 1;
                    if let (Some(tokens), Some(s)) = (tokens.as_deref_mut(), self.superior) {
                        tokens[s].size += 1;
                    }
                }
            }
            self.pos += 1;
        }

        // an unmatched opened object or array
        if tokens.is_some_and(|t| t[..self.next].iter().any(Token::is_open)) {
            return Err(Error::Partial);
        }
        Ok(count)
    }
}
