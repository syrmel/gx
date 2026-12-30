//! ini: a simple .INI file parser. A port to Rust of inih's ini.c
//! (benhoyt/inih 18d8e28), Copyright (C) 2009-2025 Ben Hoyt,
//! SPDX-License-Identifier: BSD-3-Clause (the full text is in THIRD-PARTY).
//! The counterpart of tests/corpus/inih/ini.gx.
//!
//! The original is configured by macros; here they are the fields of
//! [`Config`]. Not ported: `INI_CUSTOM_ALLOCATOR` and the allocation strategy
//! (`INI_USE_STACK`, `INI_ALLOW_REALLOC`, `INI_INITIAL_ALLOC` only decide the
//! longest line a parse accepts), the FILE error (-3).

use std::borrow::Cow;

/// Called for each name/value pair (with name and value `None` for a new
/// section when `call_on_new_section` is on, with value `None` for a name
/// alone when `allow_no_value` is on). `false` is an error, which the parse
/// reports as the line's number.
pub trait Handler {
    fn handle(
        &mut self,
        section: &[u8],
        name: Option<&[u8]>,
        value: Option<&[u8]>,
        lineno: usize,
    ) -> bool;
}

#[derive(Clone, Debug)]
#[allow(clippy::struct_excessive_bools)] // ini.h's switches, one for one
pub struct Config {
    /// indented lines continue the previous value
    pub multiline: bool,
    pub bom: bool,
    pub start_comment_prefixes: &'static [u8],
    pub inline_comments: bool,
    pub inline_comment_prefixes: &'static [u8],
    pub use_stack: bool,
    pub max_line: usize,
    pub max_section: usize,
    pub max_name: usize,
    pub allow_realloc: bool,
    pub initial_alloc: usize,
    pub stop_on_first_error: bool,
    pub call_on_new_section: bool,
    pub allow_no_value: bool,
}

/// ini.h's defaults
impl Default for Config {
    fn default() -> Self {
        Self {
            multiline: true,
            bom: true,
            start_comment_prefixes: b";#",
            inline_comments: true,
            inline_comment_prefixes: b";",
            use_stack: true,
            max_line: 200,
            max_section: 50,
            max_name: 50,
            allow_realloc: false,
            initial_alloc: 200,
            stop_on_first_error: false,
            call_on_new_section: false,
            allow_no_value: false,
        }
    }
}

/// Where the text comes from, read as `fgets` would
struct Source<'a> {
    rest: &'a [u8],
}

impl<'a> Source<'a> {
    /// Up to `num - 1` bytes, ending after a newline; `None` at the end (or
    /// when `num` is under 2)
    fn gets(&mut self, num: usize) -> Option<&'a [u8]> {
        if self.rest.is_empty() || num < 2 {
            return None;
        }
        let window = &self.rest[..self.rest.len().min(num - 1)];
        let len = window
            .iter()
            .position(|&c| c == b'\n')
            .map_or(window.len(), |i| i + 1);
        let (chunk, rest) = self.rest.split_at(len);
        self.rest = rest;
        Some(chunk)
    }
}

/// C's `isspace` in the C locale
fn is_space(c: u8) -> bool {
    c == b' ' || (9..=13).contains(&c)
}

/// `s` without its trailing white space
fn rstrip(s: &[u8]) -> &[u8] {
    let end = s.iter().rposition(|&c| !is_space(c)).map_or(0, |i| i + 1);
    &s[..end]
}

/// `s` without its leading white space
fn lskip(s: &[u8]) -> &[u8] {
    let start = s.iter().position(|&c| !is_space(c)).unwrap_or(s.len());
    &s[start..]
}

/// The first index at or after `from` of a byte of `chars` (if given) or of
/// an inline comment (a prefix byte after white space), else `s.len()`
fn find_chars_or_comment(cfg: &Config, s: &[u8], from: usize, chars: Option<&[u8]>) -> usize {
    let wanted = |c: u8| chars.is_some_and(|set| set.contains(&c));
    let mut was_space = false;
    s.iter()
        .skip(from)
        .position(|&c| {
            let found = wanted(c)
                || (cfg.inline_comments && was_space && cfg.inline_comment_prefixes.contains(&c));
            was_space = is_space(c);
            found
        })
        .map_or(s.len().max(from), |i| from + i)
}

/// `strncpy0`: at most `size - 1` bytes of `s`
fn truncated(s: &[u8], size: usize) -> &[u8] {
    &s[..s.len().min(size.saturating_sub(1))]
}

/// Up to the first NUL: what `strlen` sees
fn c_str(s: &[u8]) -> &[u8] {
    &s[..s.iter().position(|&c| c == 0).unwrap_or(s.len())]
}

/// Parses the text of an INI file: the number of the first line with an
/// error, or 0
pub fn parse_string(cfg: &Config, text: &[u8], handler: &mut impl Handler) -> usize {
    let mut src = Source { rest: text };
    let mut max_line = if cfg.use_stack {
        cfg.max_line
    } else {
        cfg.initial_alloc
    };
    // state that outlives each line
    let mut section = Vec::new();
    let mut prev_name = Vec::new();
    let mut lineno = 0;
    let mut error = 0;

    while let Some(chunk) = src.gets(max_line) {
        // borrowed from the text unless a long line has to be joined
        let mut line = Cow::Borrowed(c_str(chunk));

        if cfg.allow_realloc && !cfg.use_stack {
            while max_line < cfg.max_line
                && line.len() == max_line - 1
                && line.last() != Some(&b'\n')
            {
                max_line = (max_line * 2).min(cfg.max_line);
                let Some(more) = src.gets(max_line - line.len()) else {
                    break;
                };
                line.to_mut().extend_from_slice(c_str(more));
            }
        }

        lineno += 1;

        // if the line exceeded max_line bytes, discard till the end of the line
        if line.len() == max_line - 1 && line.last() != Some(&b'\n') {
            while let Some(abyss) = src.gets(16) {
                if error == 0 {
                    error = lineno;
                }
                if c_str(abyss).last() == Some(&b'\n') {
                    break;
                }
            }
        }

        let mut text: &[u8] = &line;
        if cfg.bom && lineno == 1 {
            text = text.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(text);
        }
        let trimmed = lskip(text);
        let indented = trimmed.len() < line.len();
        let s = rstrip(trimmed); // the line without its white space at both ends

        let ok = match s.first() {
            // start-of-line comment (or an empty line)
            None => true,
            Some(c) if cfg.start_comment_prefixes.contains(c) => true,
            // non-blank line with leading white space, a continuation of the
            // previous name's value (as per Python's configparser)
            Some(_) if cfg.multiline && !prev_name.is_empty() && indented => {
                let mut value = s;
                if cfg.inline_comments {
                    value = rstrip(&s[..find_chars_or_comment(cfg, s, 0, None)]);
                }
                handler.handle(&section, Some(&prev_name), Some(value), lineno)
            }
            // a "[section]" line
            Some(b'[') => {
                let end = find_chars_or_comment(cfg, s, 1, Some(b"]"));
                if s.get(end) == Some(&b']') {
                    section.clear();
                    section.extend_from_slice(truncated(&s[1..end], cfg.max_section));
                    prev_name.clear();
                    !cfg.call_on_new_section || handler.handle(&section, None, None, lineno)
                } else {
                    false // no ']' found on the section line
                }
            }
            // not a comment, must be a name[=:]value pair
            Some(_) => {
                let end = find_chars_or_comment(cfg, s, 0, Some(b"=:"));
                let pair = matches!(s.get(end), Some(b'=' | b':'));
                if pair || cfg.allow_no_value {
                    let mut name = rstrip(&s[..end]);
                    let value = pair.then(|| {
                        let mut value = &s[end + 1..];
                        if cfg.inline_comments {
                            value = &value[..find_chars_or_comment(cfg, value, 0, None)];
                        }
                        rstrip(lskip(value))
                    });
                    if cfg.multiline {
                        name = truncated(name, cfg.max_name);
                        prev_name.clear();
                        prev_name.extend_from_slice(name);
                    }
                    handler.handle(&section, Some(name), value, lineno)
                } else {
                    false
                }
            }
        };
        if !ok && error == 0 {
            error = lineno;
        }

        if cfg.stop_on_first_error && error != 0 {
            break;
        }
    }
    error
}

/// The file's lines: `None` if it cannot be read
pub fn parse_file(
    cfg: &Config,
    path: impl AsRef<std::path::Path>,
    handler: &mut impl Handler,
) -> Option<usize> {
    let text = std::fs::read(path).ok()?;
    Some(parse_string(cfg, &text, handler))
}
