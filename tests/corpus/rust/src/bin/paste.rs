//! paste: merge corresponding lines. A port to Rust of toybox's
//! toys/posix/paste.c (landley/toybox 6a0c0ef), Copyright 2012 Felix Janda
//! <felix.janda@posteo.de>; toybox is under the 0BSD licence (its LICENSE:
//! permission to use, copy, modify, and/or distribute this software for any
//! purpose with or without fee is hereby granted). The counterpart of
//! tests/corpus/paste.gx.
//!
//!   paste [-s] [-d DELIMITERS] [FILE...]
//!
//! Valid UTF-8 delimiters only.

use corpus::cffi::{default_sigpipe, utf8_locale, wcwidth};
use corpus::cli;
use corpus::utf8::{at, decode};
use std::io::{self, BufRead, BufWriter, Write};
use std::process::ExitCode;

/// toybox's unescape: the byte an escape letter stands for
fn unescape(c: u8) -> Option<u8> {
    Some(match c {
        b'\\' => b'\\',
        b'a' => 7,
        b'b' => 8,
        b'e' => 27,
        b'f' => 12,
        b'n' => b'\n',
        b'r' => b'\r',
        b't' => b'\t',
        b'v' => 11,
        _ => return None,
    })
}

/// Writes the delimiter at `pos` of the list and returns where the next one
/// starts. A delimiter is "", an escape, or a character with the combining
/// characters before it.
fn delimiter(list: &[u8], mut pos: usize, out: &mut impl Write) -> io::Result<usize> {
    if list.is_empty() {
    } else if list[pos] == b'\\' {
        pos += 1;
        if at(list, pos) == b'0' {
            pos += 1;
        } else if let Some(byte) = unescape(at(list, pos)) {
            out.write_all(&[byte])?;
            pos += 1;
        } else {
            out.write_all(b"\\")?;
        }
    } else {
        let start = pos;
        loop {
            let (c, size) = decode(list, pos);
            if size == 0 {
                break;
            }
            pos += size;
            match wcwidth(c) {
                0 => continue,
                w if w < 0 => pos = start + 1,
                _ => {}
            }
            break;
        }
        out.write_all(&list[start..pos])?;
    }
    Ok(if pos >= list.len() { 0 } else { pos })
}

struct Paste {
    delimiters: Vec<u8>,
    serial: bool,
    /// the open inputs; every "-" shares one
    inputs: Vec<Box<dyn BufRead>>,
    /// where each FILE operand's lines come from; none once it has ended
    sources: Vec<Option<usize>>,
    line: Vec<u8>,
}

impl Paste {
    /// The next line of source `i` into `self.line`; false once it has ended
    /// (or cannot be read: like the original, silently)
    fn read(&mut self, i: usize) -> bool {
        self.line.clear();
        let Some(input) = self.sources[i] else {
            return false;
        };
        let read = self.inputs[input].read_until(b'\n', &mut self.line);
        read.is_ok() && !self.line.is_empty()
    }

    fn files(&mut self, out: &mut impl Write) -> io::Result<()> {
        loop {
            // each line (or file) resets the delimiter cycle
            let mut pos = 0;
            let mut any = false;
            let mut i = 0;
            while self.serial || i < self.sources.len() {
                let source = if self.serial { 0 } else { i };
                let have = self.read(source);
                if !have {
                    if self.serial {
                        return Ok(());
                    }
                    self.sources[source] = None;
                    if !any {
                        i += 1;
                        continue;
                    }
                }
                // delimiters as necessary: not at the beginning or end of a
                // line, catching up if the first few files had no input but a
                // later one did
                let count = if any { 1 } else { i };
                any = true;
                for _ in 0..count {
                    pos = delimiter(&self.delimiters, pos, out)?;
                }
                if have {
                    let line = self.line.strip_suffix(b"\n").unwrap_or(&self.line);
                    out.write_all(line)?;
                }
                i += 1;
            }
            // a newline only if something was output
            if !any {
                return Ok(());
            }
            out.write_all(b"\n")?;
        }
    }
}

fn run(args: &cli::Args, mut paste: Paste, out: &mut impl Write) -> io::Result<ExitCode> {
    let dash = ["-".into()];
    let names = if args.operands.is_empty() {
        &dash[..]
    } else {
        &args.operands[..]
    };
    let mut stdin = None;
    for name in names {
        let input = match (name == "-", stdin) {
            (true, Some(input)) => input,
            (is_stdin, _) => match cli::open(name) {
                Ok(input) => {
                    paste.inputs.push(input);
                    let last = paste.inputs.len() - 1;
                    if is_stdin {
                        stdin = Some(last);
                    }
                    last
                }
                Err(e) => {
                    out.flush()?;
                    args.warn(&format!("{}: {}", name.to_string_lossy(), cli::message(&e)));
                    return Ok(ExitCode::FAILURE);
                }
            },
        };
        paste.sources.push(Some(input));
        if paste.serial {
            paste.files(out)?;
            out.write_all(b"\n")?;
            paste.sources.clear();
        }
    }
    if !paste.serial {
        paste.files(out)?;
    }
    out.flush()?;
    Ok(ExitCode::SUCCESS)
}

fn main() -> ExitCode {
    default_sigpipe();
    let Some(args) = cli::parse("d:s") else {
        return ExitCode::FAILURE;
    };
    // SAFETY: no thread has been started
    unsafe { utf8_locale() };
    let mut paste = Paste {
        delimiters: b"\t".to_vec(),
        serial: false,
        inputs: Vec::new(),
        sources: Vec::new(),
        line: Vec::new(),
    };
    for (opt, value) in &args.opts {
        match opt {
            b'd' => paste.delimiters.clone_from(value),
            b's' => paste.serial = true,
            _ => {}
        }
    }
    let mut out = BufWriter::with_capacity(1 << 16, io::stdout().lock());
    run(&args, paste, &mut out).unwrap_or_else(|e| {
        args.warn(&format!("write error: {}", cli::message(&e)));
        ExitCode::FAILURE
    })
}
