//! nl: print line numbers. A port to Rust of toybox's toys/posix/nl.c
//! (landley/toybox 6a0c0ef), Copyright 2013 CE Strake <strake888@gmail.com>;
//! toybox is under the 0BSD licence (its LICENSE: permission to use, copy,
//! modify, and/or distribute this software for any purpose with or without
//! fee is hereby granted). The counterpart of tests/corpus/nl.gx.
//!
//!   nl [-E] [-l #] [-b MODE] [-n STYLE] [-s SEPARATOR] [-v #] [-w WIDTH] [FILE...]

use corpus::cffi::{default_sigpipe, Regex};
use corpus::cli::{self, Args};
use std::ffi::CStr;
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

#[derive(Clone, Copy)]
enum Style {
    Left,
    Right,
    Zero,
}

enum Mode {
    All,
    NonEmpty,
    None,
    Pattern(Regex),
}

struct Nl {
    separator: Vec<u8>,
    style: Style,
    width: usize,
    mode: Mode,
    /// -l: only count the last of this many consecutive blank lines
    blanks: i64,
    next: i64,
    /// count of consecutive blank lines for -l; persists between files
    blank_count: i64,
    /// scratch for the number
    digits: Vec<u8>,
    /// the line as a C string
    text: Vec<u8>,
}

fn pad(out: &mut impl Write, byte: u8, n: usize) -> io::Result<()> {
    for _ in 0..n {
        out.write_all(&[byte])?;
    }
    Ok(())
}

impl Nl {
    fn number(&mut self, out: &mut impl Write) -> io::Result<()> {
        self.digits.clear();
        write!(self.digits, "{}", self.next)?;
        let fill = self.width.saturating_sub(self.digits.len());
        match self.style {
            Style::Left => {
                out.write_all(&self.digits)?;
                pad(out, b' ', fill)
            }
            Style::Right => {
                pad(out, b' ', fill)?;
                out.write_all(&self.digits)
            }
            Style::Zero => {
                let sign = usize::from(self.next < 0);
                out.write_all(&self.digits[..sign])?;
                pad(out, b'0', fill)?;
                out.write_all(&self.digits[sign..])
            }
        }
    }

    fn line(&mut self, line: &[u8], out: &mut impl Write) -> io::Result<()> {
        // the original handles a line as a C string: it ends at a NUL
        self.text.clear();
        self.text.extend_from_slice(line);
        self.text.push(0);
        let text = CStr::from_bytes_until_nul(&self.text).unwrap_or_default();
        let mut matched = match &self.mode {
            Mode::None => false,
            Mode::Pattern(re) => re.is_match(text),
            Mode::All | Mode::NonEmpty => true,
        };
        let blank = line.first() == Some(&b'\n');
        if (self.blanks != 0 || matches!(self.mode, Mode::NonEmpty)) && blank {
            matched = self.blanks != 0 && {
                self.blank_count += 1;
                self.blank_count >= self.blanks
            };
        }
        if matched {
            self.blank_count = 0;
            self.number(out)?;
            out.write_all(&self.separator)?;
            self.next = self.next.wrapping_add(1);
        } else {
            // "%*c": at least the one space
            pad(out, b' ', (self.width + self.separator.len()).max(1))?;
        }
        // borrowed again: number() needed all of self
        let end = CStr::from_bytes_until_nul(&self.text).map_or(0, CStr::count_bytes);
        out.write_all(&line[..end])
    }
}

fn options(args: &Args) -> Result<Nl, String> {
    let mut nl = Nl {
        separator: b"\t".to_vec(),
        style: Style::Right,
        width: 6,
        mode: Mode::NonEmpty,
        blanks: 0,
        next: 1,
        blank_count: 0,
        digits: Vec::new(),
        text: Vec::new(),
    };
    let mut style: &[u8] = b"rn";
    let mut mode: &[u8] = b"t";
    let mut extended = false;
    for (opt, value) in &args.opts {
        let number = || {
            cli::number(value)
                .ok_or_else(|| format!("bad -{} {}", *opt as char, cli::quoted(value)))
        };
        match opt {
            b'v' => nl.next = number()?,
            b'l' => nl.blanks = number()?,
            b'w' => {
                nl.width = usize::try_from(number()?)
                    .map_err(|_| format!("bad -w {}", cli::quoted(value)))?;
            }
            b'b' => mode = value,
            b'n' => style = value,
            b's' => nl.separator.clone_from(value),
            b'E' => extended = true,
            _ => {}
        }
    }
    nl.style = match style {
        b"ln" => Style::Left,
        b"rn" => Style::Right,
        b"rz" => Style::Zero,
        _ => return Err(format!("bad -n {}", cli::quoted(style))),
    };
    nl.mode = match mode {
        b"a" => Mode::All,
        b"t" => Mode::NonEmpty,
        b"n" => Mode::None,
        [b'p', pattern @ ..] if !pattern.is_empty() => Mode::Pattern(
            Regex::new(pattern, extended)
                .ok_or_else(|| format!("bad regex {}", cli::quoted(pattern)))?,
        ),
        _ => return Err(format!("bad -b {}", cli::quoted(mode))),
    };
    Ok(nl)
}

fn main() -> ExitCode {
    default_sigpipe();
    let Some(args) = cli::parse("v:l:w:b:n:s:E") else {
        return ExitCode::FAILURE;
    };
    let mut nl = match options(&args) {
        Ok(nl) => nl,
        Err(msg) => {
            args.warn(&msg);
            return ExitCode::FAILURE;
        }
    };
    let mut out = BufWriter::with_capacity(1 << 16, io::stdout().lock());
    let read = cli::for_each_line(&args, |line| nl.line(line, &mut out));
    match read.and_then(|all| out.flush().map(|()| all)) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(e) => {
            args.warn(&format!("write error: {}", cli::message(&e)));
            ExitCode::FAILURE
        }
    }
}
