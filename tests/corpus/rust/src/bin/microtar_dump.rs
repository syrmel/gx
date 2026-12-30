//! The driver of tests/corpus/microtar.sh for the Rust port, the counterpart
//! of tests/corpus/microtar/dump.gx (see it for the script's operations;
//! `tests/corpus/ref/microtar_dump.c` does the same for the original).
//!
//! ```text
//!   microtar_dump SCRIPT      the operations of SCRIPT, what each shows
//! ```

use corpus::microtar::{strerror, Header, Tar};
use std::fs::File;
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

fn hex(out: &mut Vec<u8>, b: &[u8]) {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    for &c in b {
        out.push(DIGITS[usize::from(c >> 4)]);
        out.push(DIGITS[usize::from(c & 15)]);
    }
}

fn unhex(s: &[u8]) -> Vec<u8> {
    let digit = |c: u8| if c <= b'9' { c - b'0' } else { c - b'a' + 10 };
    s.as_chunks::<2>()
        .0
        .iter()
        .map(|&[hi, lo]| digit(hi) << 4 | digit(lo))
        .collect()
}

fn num(s: &[u8]) -> Result<u32, String> {
    std::str::from_utf8(s)
        .ok()
        .and_then(|s| s.parse().ok())
        .ok_or_else(|| format!("bad number {:?}", String::from_utf8_lossy(s)))
}

/// the operation's result; a header or data it gave follows
#[derive(Default)]
struct Out {
    header: Option<Header>,
    data: Option<Vec<u8>>,
}

fn operate(tar: &mut Tar<File>, args: &[&[u8]], out: &mut Out) -> Result<Result<(), i32>, String> {
    Ok(match args[0] {
        b"header" => {
            let mut h = Header::default();
            let res = tar.read_header(&mut h);
            out.header = res.is_ok().then_some(h);
            res
        }
        b"next" => tar.next(),
        b"find" => {
            let mut h = Header::default();
            let res = tar.find(args[1], &mut h);
            out.header = res.is_ok().then_some(h);
            res
        }
        b"rewind" => tar.rewind(),
        b"seek" => tar.seek(num(args[1])?),
        b"read" => {
            let mut buf = vec![0; num(args[1])? as usize];
            let res = tar.read_data(&mut buf);
            if res.is_ok() {
                let mut digits = Vec::new();
                hex(&mut digits, &buf);
                out.data = Some(digits);
            }
            res
        }
        b"wheader" => tar.write_header(&Header {
            mode: num(args[1])?,
            owner: num(args[2])?,
            size: num(args[3])?,
            mtime: num(args[4])?,
            kind: num(args[5])?,
            name: args[6].to_vec(),
            linkname: args[7].to_vec(),
        }),
        b"wfile" => tar.write_file_header(args[1], num(args[2])?),
        b"wdir" => tar.write_dir_header(args[1]),
        b"wdata" => tar.write_data(&unhex(args[1])),
        b"finalize" => tar.finalize(),
        op => return Err(format!("unknown operation {}", String::from_utf8_lossy(op))),
    })
}

fn script(path: &str) -> Result<(), String> {
    let text = std::fs::read(path).map_err(|e| format!("{path}: {e}"))?;
    let mut t: Option<Tar<File>> = None;
    let mut o = BufWriter::new(io::stdout().lock());
    let mut line_out = Vec::new();
    for line in text.split(|&b| b == b'\n').filter(|l| !l.is_empty()) {
        let f: Vec<&[u8]> = line.split(|&b| b == b'\t').collect();
        let op = String::from_utf8_lossy(f[0]).into_owned();
        line_out.clear();
        if op == "open" {
            if let Some(old) = t.take() {
                old.close().map_err(|e| strerror(e).to_owned())?;
            }
            let name = String::from_utf8_lossy(f[1]);
            let mode = String::from_utf8_lossy(f[2]);
            match Tar::open(&name, &mode) {
                Ok(tar) => {
                    t = Some(tar);
                    writeln!(o, "open 0 success")
                }
                Err(e) => writeln!(o, "open {e} {}", strerror(e)),
            }
            .map_err(|e| e.to_string())?;
            continue;
        }
        let Some(tar) = t.as_mut() else {
            writeln!(o, "{op} closed").map_err(|e| e.to_string())?;
            continue;
        };
        let mut out = Out::default();
        let code = if op == "close" {
            Ok(())
        } else {
            operate(tar, &f, &mut out)?
        };
        let code = code.err().unwrap_or(0);
        writeln!(
            o,
            "{op} {code} {} {} {} {}",
            strerror(code),
            tar.pos,
            tar.remaining_data,
            tar.last_header
        )
        .map_err(|e| e.to_string())?;
        if let Some(h) = out.header {
            write!(
                o,
                "h {} {} {} {} {} ",
                h.mode, h.owner, h.size, h.mtime, h.kind
            )
            .map_err(|e| e.to_string())?;
            hex(&mut line_out, &h.name);
            line_out.push(b' ');
            hex(&mut line_out, &h.linkname);
            line_out.push(b'\n');
        }
        if let Some(d) = out.data {
            line_out.extend_from_slice(b"d ");
            line_out.extend_from_slice(&d);
            line_out.push(b'\n');
        }
        o.write_all(&line_out).map_err(|e| e.to_string())?;
        if op == "close" {
            if let Some(tar) = t.take() {
                tar.close().map_err(|e| strerror(e).to_owned())?;
            }
        }
    }
    if let Some(tar) = t {
        tar.close().map_err(|e| strerror(e).to_owned())?;
    }
    o.flush().map_err(|e| e.to_string())
}

fn code(e: i32) -> String {
    strerror(e).to_owned()
}

fn bench_write(path: &str, n: u32) -> Result<(), String> {
    let mut t = Tar::open(path, "w").map_err(code)?;
    for i in 0..n {
        let data: Vec<u8> = (0..100_u32)
            .map(|j| (i.wrapping_mul(7).wrapping_add(j)).to_le_bytes()[0])
            .collect();
        t.write_file_header(format!("file{i}").as_bytes(), 100)
            .and_then(|()| t.write_data(&data))
            .map_err(code)?;
    }
    t.finalize().map_err(code)?;
    println!("files {n} pos {}", t.pos);
    t.close().map_err(code)
}

fn bench_list(path: &str, rounds: u32) -> Result<(), String> {
    let (mut files, mut bytes, mut sum) = (0_u64, 0_u64, 0_u64);
    for _ in 0..rounds {
        (files, bytes, sum) = (0, 0, 0);
        let mut t = Tar::open(path, "r").map_err(code)?;
        let mut data = [0; 100];
        loop {
            let mut h = Header::default();
            match t.read_header(&mut h) {
                Err(corpus::microtar::ENULLRECORD) => break,
                r => r.map_err(code)?,
            }
            let part = data.get_mut(..h.size as usize).ok_or("a file too large")?;
            t.read_data(part).and_then(|()| t.next()).map_err(code)?;
            files += 1;
            bytes += u64::from(h.size);
            sum += h.name.len() as u64 + part.iter().map(|&c| u64::from(c)).sum::<u64>();
        }
        t.close().map_err(code)?;
    }
    println!("files {files} bytes {bytes} sum {sum}");
    Ok(())
}

fn bench(args: &[String]) -> Result<(), String> {
    let [_, _, mode, path, n] = args else {
        return Err("usage: microtar_dump bench write PATH N | bench list PATH ROUNDS".into());
    };
    let n = n.parse().map_err(|_| format!("bad number {n:?}"))?;
    match mode.as_str() {
        "write" => bench_write(path, n),
        "list" => bench_list(path, n),
        _ => Err("usage: microtar_dump bench write PATH N | bench list PATH ROUNDS".into()),
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    let result = match &args[..] {
        [_, mode, ..] if mode == "bench" => bench(&args),
        [_, path] => script(path),
        _ => Err("usage: microtar_dump SCRIPT | microtar_dump bench ...".into()),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("microtar_dump: {e}");
            ExitCode::from(2)
        }
    }
}
