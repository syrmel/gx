//! The lenient UTF-8 decoding fold and paste do (the originals use the C
//! library's mbrtowc on valid input): an invalid byte is a character of its
//! own.

/// The byte at `i`, or 0 past the end (the originals read a C string)
#[inline]
#[must_use]
pub fn at(s: &[u8], i: usize) -> u8 {
    s.get(i).copied().unwrap_or(0)
}

/// The character at `s[i..]`: its code point and length in bytes, `(0, 0)` at
/// a NUL or the end
#[inline]
#[must_use]
pub fn decode(s: &[u8], i: usize) -> (u32, usize) {
    let lead = at(s, i);
    let (len, mut code) = match lead {
        0 => return (0, 0),
        0xF0..=0xF4 => (4, u32::from(lead & 0x07)),
        0xE0..=0xEF => (3, u32::from(lead & 0x0F)),
        0xC2..=0xDF => (2, u32::from(lead & 0x1F)),
        _ => return (u32::from(lead), 1),
    };
    for k in 1..len {
        let next = at(s, i + k);
        if next & 0xC0 != 0x80 {
            return (u32::from(lead), 1);
        }
        code = code << 6 | u32::from(next & 0x3F);
    }
    // an overlong form, a surrogate or past U+10FFFF
    let valid = match len {
        3 => code >= 0x800 && !(0xD800..0xE000).contains(&code),
        4 => (0x10000..=0x10_FFFF).contains(&code),
        _ => true,
    };
    if valid {
        (code, len)
    } else {
        (u32::from(lead), 1)
    }
}
