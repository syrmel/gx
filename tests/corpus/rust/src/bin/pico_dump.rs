//! picohttpparser's results, printed: the driver of
//! tests/corpus/picohttpparser.sh for the Rust port, the counterpart of
//! tests/corpus/picohttpparser/dump.gx (`tests/corpus/ref/pico_dump.c` prints
//! the same for the original, and describes the records).
//!
//! ```text
//!   pico_dump FILE            every record of FILE parsed and printed
//!   pico_dump bench N FILE    the records parsed N times, the results summed
//! ```

use corpus::pico::{self, Decoder, Error, Header, Request, Response};
use std::hint::black_box;
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

const MAXCAP: usize = 64;

struct Rec<'a> {
    mode: &'a [u8],
    a: usize,
    cap: usize,
    consume: bool,
    data: &'a [u8],
}

fn hash(s: &[u8]) -> u64 {
    s.iter().fold(14_695_981_039_346_656_037, |h, &c| {
        (h ^ u64::from(c)).wrapping_mul(1_099_511_628_211)
    })
}

/// A length, as the sums count it
fn int(n: usize) -> i64 {
    i64::try_from(n).expect("a length fits")
}

/// The original's return value
fn code(r: Result<usize, Error>) -> i64 {
    r.map_or_else(|e| e as i64, int)
}

fn string(out: &mut impl Write, name: &str, s: Option<&[u8]>) -> io::Result<()> {
    match s {
        Some(s) => write!(out, " {name} {}:{}", s.len(), hash(s)),
        None => write!(out, " {name} -"),
    }
}

fn headers_out(out: &mut impl Write, headers: &[Header]) -> io::Result<()> {
    writeln!(out, " n {}", headers.len())?;
    for h in headers {
        write!(out, "h")?;
        string(out, "name", h.name)?;
        string(out, "value", Some(h.value))?;
        writeln!(out)?;
    }
    Ok(())
}

fn length(s: Option<&[u8]>) -> i64 {
    s.map_or(0, |s| int(s.len()))
}

fn parse(r: &Rec, out: Option<&mut dyn Write>) -> io::Result<i64> {
    let mut room = [Header::default(); MAXCAP];
    let headers = &mut room[..r.cap];
    let mut n = 0;
    let mut sum;
    let mut sink = io::sink();
    let show = out.is_some();
    let mut out: &mut dyn Write = out.unwrap_or(&mut sink);
    match r.mode {
        b"req" => {
            let mut req = Request::default();
            let ret = code(pico::parse_request(r.data, &mut req, headers, &mut n, r.a));
            sum = ret + i64::from(req.minor_version) + length(req.method) + length(req.path);
            if show {
                write!(out, "req {ret} minor {}", req.minor_version)?;
                string(&mut out, "method", req.method)?;
                string(&mut out, "path", req.path)?;
            }
        }
        b"resp" => {
            let mut resp = Response::default();
            let ret = code(pico::parse_response(
                r.data, &mut resp, headers, &mut n, r.a,
            ));
            sum = ret + i64::from(resp.minor_version) + i64::from(resp.status) + length(resp.msg);
            if show {
                write!(
                    out,
                    "resp {ret} minor {} status {}",
                    resp.minor_version, resp.status
                )?;
                string(&mut out, "msg", resp.msg)?;
            }
        }
        _ => {
            sum = code(pico::parse_headers(r.data, headers, &mut n, r.a));
            if show {
                write!(out, "hdrs {sum}")?;
            }
        }
    }
    for h in &headers[..n] {
        sum += length(h.name) + int(h.value.len());
    }
    if show {
        headers_out(&mut out, &headers[..n])?;
    }
    Ok(sum + int(n))
}

/// `buf` holds at least `r.data.len()` bytes
fn chunk(r: &Rec, buf: &mut [u8], mut out: Option<&mut dyn Write>) -> io::Result<i64> {
    let mut d = Decoder {
        consume_trailer: r.consume,
        ..Decoder::default()
    };
    let (mut off, mut ready, mut sum) = (0, 0, 0);
    loop {
        let mut k = r.data.len() - off;
        if r.a != 0 && r.a < k {
            k = r.a;
        }
        buf[ready..ready + k].copy_from_slice(&r.data[off..off + k]);
        off += k;
        let (size, ret) = d.decode(&mut buf[ready..ready + k]);
        ready += size;
        let code = code(ret);
        sum += code + int(size);
        if let Some(out) = out.as_deref_mut() {
            write!(
                out,
                "chunk {code} size {size} data {} hex {} state {} read {} over {} left {} hash {}",
                u8::from(d.is_in_data()),
                d.hex_count,
                d.state as u8,
                d.total_read,
                d.total_overhead,
                d.bytes_left_in_chunk,
                hash(&buf[..ready])
            )?;
            if let Ok(rest) = ret {
                write!(out, " rest {}", hash(&buf[ready..ready + rest]))?;
            }
            writeln!(out)?;
        }
        if ret != Err(Error::Partial) || off >= r.data.len() {
            break;
        }
    }
    Ok(sum + int(ready))
}

fn number(s: &[u8]) -> Option<usize> {
    std::str::from_utf8(s).ok()?.parse().ok()
}

fn records(mut text: &[u8]) -> Option<Vec<Rec<'_>>> {
    let mut out = Vec::new();
    while !text.is_empty() {
        let nl = text.iter().position(|&c| c == b'\n')?;
        let mut f = text[..nl].split(|&c| c == b' ');
        let mode = f.next()?;
        let a = number(f.next()?)?;
        let cap = number(f.next()?)?;
        let consume = number(f.next()?)? != 0;
        let len = number(f.next()?)?;
        let rest = &text[nl + 1..];
        if cap > MAXCAP || len >= rest.len() {
            return None;
        }
        out.push(Rec {
            mode,
            a,
            cap,
            consume,
            data: &rest[..len],
        });
        text = &rest[len + 1..];
    }
    Some(out)
}

fn run(times: Option<usize>, recs: &[Rec]) -> io::Result<()> {
    let mut out = BufWriter::new(io::stdout().lock());
    let big = recs.iter().map(|r| r.data.len()).max().unwrap_or(0);
    let mut scratch = vec![0; big];
    let mut sum = 0;
    for _ in 0..times.unwrap_or(1) {
        for r in recs {
            let show: Option<&mut dyn Write> = match times {
                Some(_) => None,
                None => Some(&mut out),
            };
            sum += if r.mode == b"chunk" {
                chunk(r, &mut scratch, show)?
            } else {
                parse(black_box(r), show)?
            };
        }
    }
    if times.is_some() {
        writeln!(out, "records {} sum {sum}", recs.len())?;
    }
    out.flush()
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let (times, path) = match args.as_slice() {
        [path] => (None, path),
        [b, n, path] if b == "bench" => {
            let Ok(n) = n.parse() else {
                eprintln!("pico_dump: bad count {n}");
                return ExitCode::from(2);
            };
            (Some(n), path)
        }
        _ => {
            eprintln!("usage: pico_dump FILE | bench N FILE");
            return ExitCode::from(2);
        }
    };
    let text = match std::fs::read(path) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("pico_dump: {path}: {e}");
            return ExitCode::from(2);
        }
    };
    let Some(recs) = records(&text) else {
        eprintln!("pico_dump: {path}: bad record");
        return ExitCode::from(2);
    };
    match run(times, &recs) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("pico_dump: {e}");
            ExitCode::FAILURE
        }
    }
}
