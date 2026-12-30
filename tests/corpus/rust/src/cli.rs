//! What the three filters share: getopt-style options, the lines of the
//! input files, and messages as `prog: text`.

use std::ffi::OsString;
use std::fs::File;
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::ffi::OsStringExt;

pub struct Args {
    /// the name the program was run by
    pub prog: String,
    /// the options in order, each with its argument (empty if it takes none)
    pub opts: Vec<(u8, Vec<u8>)>,
    /// the operands
    pub operands: Vec<OsString>,
}

impl Args {
    pub fn warn(&self, msg: &str) {
        // a message that cannot be written is dropped (eprintln! would panic)
        let _ = writeln!(io::stderr(), "{}: {msg}", self.prog);
    }
}

/// An I/O error's text as the C library words it
#[must_use]
pub fn message(e: &io::Error) -> String {
    let mut text = e.to_string();
    if let Some(i) = text.find(" (os error ") {
        text.truncate(i);
    }
    text
}

/// An argument for a message, in quotes
#[must_use]
pub fn quoted(s: &[u8]) -> String {
    let s = String::from_utf8_lossy(s);
    format!("'{}'", s.replace('\\', "\\\\").replace('\'', "\\'"))
}

/// Splits the command line by getopt's rules. `spec` is getopt's: a letter,
/// followed by `:` if it takes an argument. Options and operands may be
/// mixed; `--` ends the options; `-` is an operand.
///
/// `None`: an unknown option or a missing argument, already reported on
/// stderr.
#[must_use]
pub fn parse(spec: &str) -> Option<Args> {
    let mut words = std::env::args_os();
    let prog = words.next().unwrap_or_default();
    let mut args = Args {
        prog: prog.to_string_lossy().into_owned(),
        opts: Vec::new(),
        operands: Vec::new(),
    };
    while let Some(arg) = words.next() {
        let bytes = arg.into_vec();
        if bytes == b"--" {
            args.operands.extend(words.by_ref());
            break;
        }
        if bytes.len() < 2 || bytes[0] != b'-' {
            args.operands.push(OsString::from_vec(bytes));
            continue;
        }
        let mut j = 1;
        while j < bytes.len() {
            let c = bytes[j];
            j += 1;
            let Some(i) = spec.bytes().position(|s| s == c && s != b':') else {
                args.warn(&format!("invalid option -- '{}'", c as char));
                return None;
            };
            if spec.as_bytes().get(i + 1) != Some(&b':') {
                args.opts.push((c, Vec::new()));
                continue;
            }
            let value = if j < bytes.len() {
                bytes[j..].to_vec()
            } else if let Some(next) = words.next() {
                next.into_vec()
            } else {
                args.warn(&format!("option requires an argument -- '{}'", c as char));
                return None;
            };
            args.opts.push((c, value));
            break;
        }
    }
    Some(args)
}

/// A number given as an option's argument
#[must_use]
pub fn number(value: &[u8]) -> Option<i64> {
    std::str::from_utf8(value).ok()?.parse().ok()
}

/// A FILE operand opened for reading, `-` being standard input
///
/// # Errors
/// The file cannot be opened.
pub fn open(name: &OsString) -> io::Result<Box<dyn BufRead>> {
    Ok(if name == "-" {
        Box::new(io::stdin().lock())
    } else {
        Box::new(BufReader::with_capacity(1 << 16, File::open(name)?))
    })
}

/// Calls `each` with every line of each FILE (of standard input if there is
/// none), the newline included, in one reused buffer. A file that cannot be
/// opened or read is reported and the rest are still read; the result says
/// whether all of them were.
///
/// # Errors
/// Only what `each` returns.
pub fn for_each_line(
    args: &Args,
    mut each: impl FnMut(&[u8]) -> io::Result<()>,
) -> io::Result<bool> {
    let dash = [OsString::from("-")];
    let files = if args.operands.is_empty() {
        &dash[..]
    } else {
        &args.operands[..]
    };
    let mut all = true;
    let mut line = Vec::new();
    for name in files {
        let mut input = match open(name) {
            Ok(input) => input,
            Err(e) => {
                args.warn(&format!("{}: {}", name.to_string_lossy(), message(&e)));
                all = false;
                continue;
            }
        };
        loop {
            line.clear();
            match input.read_until(b'\n', &mut line) {
                Ok(0) => break,
                Ok(_) => each(&line)?,
                Err(e) => {
                    args.warn(&format!("{}: {}", name.to_string_lossy(), message(&e)));
                    all = false;
                    break;
                }
            }
        }
    }
    Ok(all)
}
