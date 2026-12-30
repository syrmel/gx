//! The libc calls the originals make, and all of this crate's `unsafe`: the
//! C locale's `wcwidth` and `iswspace` (fold, paste) and POSIX regular
//! expressions, basic and extended (nl -b pREGEX).

use std::ffi::{c_char, c_int, c_void, CStr, CString};

/// `regex_t`, opaque here: larger and no less aligned than glibc's and musl's
#[repr(C, align(16))]
struct RegexT([u8; 256]);

const LC_CTYPE: c_int = 0;
const REG_EXTENDED: c_int = 1;
const REG_NOSUB: c_int = 8;
const SIGPIPE: c_int = 13;
const SIG_DFL: usize = 0;

extern "C" {
    fn setlocale(category: c_int, locale: *const c_char) -> *mut c_char;
    #[link_name = "wcwidth"]
    fn c_wcwidth(wc: i32) -> c_int;
    #[link_name = "iswspace"]
    fn c_iswspace(wc: u32) -> c_int;
    fn regcomp(preg: *mut RegexT, pattern: *const c_char, cflags: c_int) -> c_int;
    fn regexec(
        preg: *const RegexT,
        string: *const c_char,
        nmatch: usize,
        pmatch: *mut c_void,
        eflags: c_int,
    ) -> c_int;
    fn regfree(preg: *mut RegexT);
    fn signal(signum: c_int, handler: usize) -> usize;
}

/// A closed pipe ends the program quietly, as it does a C filter (Rust's
/// runtime ignores the signal).
pub fn default_sigpipe() {
    // SAFETY: restores the default action; no handler of our own is involved
    unsafe { signal(SIGPIPE, SIG_DFL) };
}

/// Sets the character type of the C library to C.UTF-8.
///
/// # Safety
/// No other thread may be running: `setlocale` changes global state.
pub unsafe fn utf8_locale() {
    // SAFETY: a NUL-terminated literal; the caller says no other thread runs
    unsafe { setlocale(LC_CTYPE, c"C.UTF-8".as_ptr()) };
}

/// The columns a character takes: negative if it is not printable
#[must_use]
pub fn wcwidth(c: u32) -> i32 {
    // SAFETY: takes any value
    unsafe { c_wcwidth(c.cast_signed()) }
}

#[must_use]
pub fn iswspace(c: u32) -> bool {
    // SAFETY: takes any value
    unsafe { c_iswspace(c) != 0 }
}

/// A compiled POSIX regular expression
pub struct Regex(Box<RegexT>);

impl Regex {
    #[must_use]
    pub fn new(pattern: &[u8], extended: bool) -> Option<Self> {
        let pattern = CString::new(pattern).ok()?;
        let flags = REG_NOSUB | if extended { REG_EXTENDED } else { 0 };
        let mut preg = Box::new(RegexT([0; 256]));
        // SAFETY: preg is large enough for a regex_t, pattern is a C string
        let status = unsafe { regcomp(&raw mut *preg, pattern.as_ptr(), flags) };
        (status == 0).then(|| Self(preg))
    }

    /// Whether the expression matches `text`
    #[must_use]
    pub fn is_match(&self, text: &CStr) -> bool {
        // SAFETY: compiled by regcomp; text is a C string
        unsafe {
            regexec(
                &raw const *self.0,
                text.as_ptr(),
                0,
                std::ptr::null_mut(),
                0,
            ) == 0
        }
    }
}

impl Drop for Regex {
    fn drop(&mut self) {
        // SAFETY: compiled by regcomp, freed once
        unsafe { regfree(&raw mut *self.0) };
    }
}
