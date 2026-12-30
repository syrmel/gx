//! fold: line wrap input. A port to Rust of toybox's toys/posix/fold.c
//! (landley/toybox 6a0c0ef), Copyright 2023 Rob Landley <rob@landley.net>;
//! toybox is under the 0BSD licence (its LICENSE: permission to use, copy,
//! modify, and/or distribute this software for any purpose with or without
//! fee is hereby granted). The counterpart of tests/corpus/fold.gx.
//!
//!   fold [-bs] [-w WIDTH] [FILE...]
//!
//! Valid UTF-8 only, and a NUL ends its line, as in the original. Every FILE
//! is read once (tests/corpus/LOG-fold.md).

use corpus::cffi::{default_sigpipe, iswspace, utf8_locale, wcwidth};
use corpus::cli;
use corpus::utf8::{at, decode};
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

struct Fold {
    width: i64,
    bytes: bool,
    spaces: bool,
}

impl Fold {
    fn line(&self, line: &[u8], out: &mut impl Write) -> io::Result<()> {
        let (mut start, mut len, mut space) = (0, 0, 0);
        let mut width = 0_i64;
        loop {
            let c = at(line, start + len);
            let (cc, size, columns) = if self.bytes {
                (u32::from(c), 1, 1)
            } else {
                let (cc, size) = decode(line, start + len);
                let columns = if cc == 9 {
                    8 - (width & 7)
                } else if size > 0 {
                    i64::from(wcwidth(cc).max(0))
                } else {
                    0
                };
                (cc, size.max(1), columns)
            };
            let next = at(line, start + len + size);
            if matches!(cc, 0 | 10 | 13) {
                // the line, or what is left of it, ended
                if cc != 0 {
                    len += 1;
                }
                if len == 0 {
                    return Ok(());
                }
                out.write_all(&line[start..start + len])?;
                start += len;
                (len, width, space) = (0, 0, 0);
            } else if !self.bytes && cc == 8 {
                width = (width - 1).max(0);
                len += 1;
            } else if width + columns > self.width
                && next != 8
                && (len > 0 || !matches!(next, 0 | 10 | 13))
            {
                // time to wrap
                if len == 0 {
                    len += size;
                }
                if space == 0 {
                    space = len;
                }
                out.write_all(&line[start..start + space])?;
                out.write_all(b"\n")?;
                start += space;
                (len, width, space) = (0, 0, 0);
            } else {
                len += size;
                width += columns;
                // -b: the original's char is signed, so no byte above ASCII is
                // a space
                if self.spaces && (!self.bytes || cc < 0x80) && iswspace(cc) {
                    space = len;
                }
            }
        }
    }
}

fn main() -> ExitCode {
    default_sigpipe();
    let Some(args) = cli::parse("bsw:") else {
        return ExitCode::FAILURE;
    };
    // SAFETY: no thread has been started
    unsafe { utf8_locale() };
    let mut fold = Fold {
        width: 80,
        bytes: false,
        spaces: false,
    };
    for (opt, value) in &args.opts {
        match opt {
            b'b' => fold.bytes = true,
            b's' => fold.spaces = true,
            b'w' => match cli::number(value) {
                Some(w) if w >= 1 => fold.width = w,
                _ => {
                    args.warn(&format!("bad -w {}", cli::quoted(value)));
                    return ExitCode::FAILURE;
                }
            },
            _ => {}
        }
    }
    let mut out = BufWriter::with_capacity(1 << 16, io::stdout().lock());
    let read = cli::for_each_line(&args, |line| fold.line(line, &mut out));
    match read.and_then(|all| out.flush().map(|()| all)) {
        Ok(true) => ExitCode::SUCCESS,
        Ok(false) => ExitCode::FAILURE,
        Err(e) => {
            args.warn(&format!("write error: {}", cli::message(&e)));
            ExitCode::FAILURE
        }
    }
}
