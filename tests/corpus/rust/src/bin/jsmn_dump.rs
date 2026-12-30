//! jsmn's tokens, printed: the driver of tests/corpus/jsmn.sh for the Rust
//! port, the counterpart of tests/corpus/jsmn/dump.gx
//! (`tests/corpus/ref/jsmn_dump.c` prints the same for the original).
//!
//! ```text
//!   jsmn_dump CONFIG FILE        CONFIG: default, strict, parent_links or both
//!   jsmn_dump bench N FILE       parse FILE's text N times, a token sum
//! ```

use corpus::jsmn::{Error, Parser, Token};
use std::hint::black_box;
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

/// The original's return value
fn code(r: Result<usize, Error>) -> String {
    r.map_or_else(|e| (e as i32).to_string(), |n| n.to_string())
}

fn state(out: &mut impl Write, r: Result<usize, Error>, p: &Parser) -> io::Result<()> {
    let superior = p
        .superior
        .map_or_else(|| "-1".to_owned(), |s| s.to_string());
    writeln!(
        out,
        "r {} pos {} next {} super {superior}",
        code(r),
        p.pos,
        p.next
    )
}

fn show(
    out: &mut impl Write,
    strict: bool,
    links: bool,
    text: &[u8],
    room: usize,
) -> io::Result<()> {
    let mut p = Parser::new(strict, links);
    let mut tokens = vec![Token::default(); room];
    let r = p.parse(text, Some(&mut tokens));
    write!(out, "cap {room} ")?;
    state(out, r, &p)?;
    for (i, t) in tokens[..p.next].iter().enumerate() {
        write!(
            out,
            "{i} {} {} {} {}",
            t.kind as i32, t.start, t.end, t.size
        )?;
        if links {
            write!(out, " {}", t.parent)?;
        }
        writeln!(out)?;
    }
    Ok(())
}

fn bench(n: u32, text: &[u8]) -> Result<(), Error> {
    let needed = Parser::new(false, false).parse(text, None)?;
    let mut tokens = vec![Token::default(); needed];
    let mut sum = 0_i64;
    let mut parsed = 0;
    for _ in 0..n {
        parsed = Parser::new(false, false).parse(black_box(text), Some(&mut tokens))?;
        for t in &tokens[..parsed] {
            sum += i64::from(t.kind as i32)
                + i64::from(t.start)
                + i64::from(t.end)
                + i64::from(t.size);
        }
    }
    println!("r {parsed} sum {sum}");
    Ok(())
}

fn usage(msg: &str) -> ExitCode {
    eprintln!("jsmn_dump: {msg}");
    ExitCode::from(2)
}

fn run(args: &[String]) -> io::Result<ExitCode> {
    match args {
        [mode, n, path] if mode == "bench" => {
            let Ok(n) = n.parse() else {
                return Ok(usage("bad count"));
            };
            if let Err(e) = bench(n, &std::fs::read(path)?) {
                return Ok(usage(&format!("parse error {e:?}")));
            }
        }
        [config, path] => {
            let strict = config == "strict" || config == "both";
            let links = config == "parent_links" || config == "both";
            if config != "default" && !strict && !links {
                return Ok(usage("unknown config"));
            }
            let text = std::fs::read(path)?;
            let mut out = BufWriter::new(io::stdout().lock());
            let mut p = Parser::new(strict, links);
            let r = p.parse(&text, None);
            write!(out, "count ")?;
            state(&mut out, r, &p)?;
            for room in [0, 1, 2, 3, 5, 8, 4096] {
                show(&mut out, strict, links, &text, room)?;
            }
            out.flush()?;
        }
        _ => return Ok(usage("usage: CONFIG FILE | bench N FILE")),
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
