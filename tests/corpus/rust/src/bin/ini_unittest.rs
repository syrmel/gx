//! The tests of inih (`tests/unittest.c` and `unittest_string.c`, benhoyt/inih
//! 18d8e28, Copyright (C) 2009-2025 Ben Hoyt, BSD-3-Clause) on the Rust port:
//! the counterpart of tests/corpus/inih/unittest.gx, with its modes:
//!
//! ```text
//!   ini_unittest VARIANT DIR          a baseline of the original
//!   ini_unittest dump VARIANT FILE    what tests/corpus/ref/ini_dump.c prints
//!   ini_unittest bench N FILE         parse FILE's text N times, counting
//! ```

use corpus::inih::{self, Config, Handler};
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

/// The handler of both tests: prints what it is given, as the C dumper does
struct Dumper<W> {
    out: W,
    /// `unittest_string.c`'s dumper
    string: bool,
    /// `INI_HANDLER_LINENO`: the line number is printed too
    lineno: bool,
    /// the user value of this parse
    u: i32,
    /// the user value of the last call
    user: i32,
    prev: Vec<u8>,
    failed: Option<io::Error>,
}

impl<W: Write> Dumper<W> {
    fn section(&mut self, section: &[u8]) -> io::Result<()> {
        self.out.write_all(b"... [")?;
        self.out.write_all(section)?;
        self.out.write_all(b"]\n")?;
        self.prev.clear();
        self.prev.extend_from_slice(section);
        Ok(())
    }

    fn dump(
        &mut self,
        section: &[u8],
        name: Option<&[u8]>,
        value: Option<&[u8]>,
        lineno: usize,
    ) -> io::Result<bool> {
        if self.string {
            if section != self.prev {
                self.section(section)?;
            }
            self.out.write_all(b"... ")?;
            self.out.write_all(name.unwrap_or(b"(null)"))?;
            self.out.write_all(b"=")?;
            self.out.write_all(value.unwrap_or(b"(null)"))?;
            self.out.write_all(b";\n")?;
            return Ok(true);
        }
        let Some(name) = name else {
            // a new section (the C test prints it whether or not it changed)
            self.section(section)?;
            return Ok(true);
        };
        if section != self.prev {
            self.section(section)?;
        }
        self.out.write_all(b"... ")?;
        self.out.write_all(name)?;
        if let Some(value) = value {
            self.out.write_all(b"=")?;
            self.out.write_all(value)?;
        }
        self.out.write_all(b";")?;
        if self.lineno {
            write!(self.out, "  line {lineno}")?;
        }
        self.out.write_all(b"\n")?;
        Ok(!(name == b"user" && value == Some(b"parse_error")))
    }

    /// One parse of a test, its result line, and the next user value
    fn test(
        &mut self,
        name: &str,
        parse: impl FnOnce(&mut Self) -> Option<usize>,
    ) -> io::Result<()> {
        self.prev.clear();
        let result = parse(self);
        if let Some(e) = self.failed.take() {
            return Err(e);
        }
        match result {
            Some(e) => write!(self.out, "{name}: e={e}")?,
            None => write!(self.out, "{name}: e=-1")?,
        }
        writeln!(self.out, " user={}", self.user)?;
        self.u += 1;
        Ok(())
    }
}

impl<W: Write> Handler for Dumper<W> {
    fn handle(
        &mut self,
        section: &[u8],
        name: Option<&[u8]>,
        value: Option<&[u8]>,
        lineno: usize,
    ) -> bool {
        self.user = self.u;
        self.dump(section, name, value, lineno).unwrap_or_else(|e| {
            self.failed = Some(e);
            false
        })
    }
}

/// The handler of the benchmark
#[derive(Default)]
struct Counter {
    calls: u64,
    bytes: u64,
}

impl Handler for Counter {
    fn handle(
        &mut self,
        section: &[u8],
        name: Option<&[u8]>,
        value: Option<&[u8]>,
        _: usize,
    ) -> bool {
        self.calls += 1;
        self.bytes +=
            (section.len() + name.map_or(0, <[u8]>::len) + value.map_or(0, <[u8]>::len)) as u64;
        true
    }
}

/// The `Config`, and whether the string test's dumper and the line number apply
fn variant(name: &str) -> Option<(Config, bool, bool)> {
    let mut cfg = Config::default();
    let (mut string, mut lineno) = (false, false);
    match name {
        "multi" => {}
        "multi_max_line" => cfg.max_line = 20,
        "single" => cfg.multiline = false,
        "disallow_inline_comments" => cfg.inline_comments = false,
        "stop_on_first_error" => cfg.stop_on_first_error = true,
        "handler_lineno" => lineno = true,
        "string" => {
            cfg.max_line = 20;
            string = true;
        }
        "heap" => cfg.use_stack = false,
        "heap_max_line" => {
            cfg.use_stack = false;
            cfg.max_line = 20;
            cfg.initial_alloc = 20;
        }
        "heap_realloc" => {
            cfg.use_stack = false;
            cfg.allow_realloc = true;
            cfg.initial_alloc = 5;
        }
        "heap_realloc_max_line" => {
            cfg.use_stack = false;
            cfg.max_line = 20;
            cfg.allow_realloc = true;
            cfg.initial_alloc = 5;
        }
        "heap_string" => {
            cfg.use_stack = false;
            cfg.max_line = 20;
            cfg.initial_alloc = 20;
            string = true;
        }
        "call_handler_on_new_section" => cfg.call_on_new_section = true,
        "allow_no_value" => cfg.allow_no_value = true,
        _ => return None,
    }
    Some((cfg, string, lineno))
}

const STRINGS: [(&str, &str); 6] = [
    ("empty string", ""),
    ("basic", "[section]\nfoo = bar\nbazz = buzz quxx"),
    ("crlf", "[section]\r\nhello = world\r\nforty_two = 42\r\n"),
    ("long line", "[sec]\nfoo = 01234567890123456789\nbar=4321\n"),
    ("long continued", "[sec]\nfoo = 0123456789012bix=1234\n"),
    ("error", "[s]\na=1\nb\nc=3"),
];

const FILES: [&str; 13] = [
    "no_file.ini",
    "normal.ini",
    "bad_section.ini",
    "bad_comment.ini",
    "user_error.ini",
    "multi_line.ini",
    "bad_multi.ini",
    "bom.ini",
    "duplicate_sections.ini",
    "no_value.ini",
    "long_section.ini",
    "long_line.ini",
    "name_only_after_error.ini",
];

fn usage(msg: &str) -> ExitCode {
    eprintln!("ini_unittest: {msg}");
    ExitCode::from(2)
}

fn run(args: &[String]) -> io::Result<ExitCode> {
    let out = BufWriter::new(io::stdout().lock());
    let dumper = |string, lineno| Dumper {
        out,
        string,
        lineno,
        u: 100,
        user: 0,
        prev: Vec::new(),
        failed: None,
    };
    match args {
        [mode, n, path] if mode == "bench" => {
            let Ok(n) = n.parse::<u32>() else {
                return Ok(usage("bad count"));
            };
            let text = std::fs::read(path)?;
            let cfg = Config::default();
            let mut counter = Counter::default();
            let mut error = 0;
            for _ in 0..n {
                error = inih::parse_string(&cfg, std::hint::black_box(&text), &mut counter);
            }
            println!("calls={} bytes={} e={error}", counter.calls, counter.bytes);
        }
        [mode, name, path] if mode == "dump" => {
            let Some((cfg, string, lineno)) = variant(name) else {
                return Ok(usage("unknown variant"));
            };
            let text = std::fs::read(path)?;
            let mut d = dumper(string, lineno);
            let e = inih::parse_string(&cfg, &text, &mut d);
            if let Some(e) = d.failed {
                return Err(e);
            }
            writeln!(d.out, "e={e} user={}", d.user)?;
            d.out.flush()?;
        }
        [name, dir] => {
            let Some((cfg, string, lineno)) = variant(name) else {
                return Ok(usage("unknown variant"));
            };
            let mut d = dumper(string, lineno);
            if string {
                for (name, text) in STRINGS {
                    d.test(name, |d| Some(inih::parse_string(&cfg, text.as_bytes(), d)))?;
                }
            } else {
                for file in FILES {
                    d.test(file, |d| inih::parse_file(&cfg, format!("{dir}/{file}"), d))?;
                }
            }
            d.out.flush()?;
        }
        _ => {
            return Ok(usage(
                "usage: VARIANT DIR | dump VARIANT FILE | bench N FILE",
            ))
        }
    }
    Ok(ExitCode::SUCCESS)
}

fn main() -> ExitCode {
    // a path that is not UTF-8 is not found, not a panic
    let args: Vec<String> = std::env::args_os()
        .skip(1)
        .map(|a| a.to_string_lossy().into_owned())
        .collect();
    run(&args).unwrap_or_else(|e| usage(&e.to_string()))
}
