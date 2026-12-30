//! The driver of tests/corpus/lru.sh for the Rust port, the counterpart of
//! tests/corpus/lru/dump.gx (`tests/corpus/ref/lru_dump.go` does the same for
//! the original; see the G one for the script and the benchmark).
//!
//! ```text
//!   lru_dump SCRIPT                  the operations of SCRIPT, what each shows
//!   lru_dump bench OPS CAP KEYS      a summary of OPS generated operations
//! ```

use corpus::lru::Cache;
use std::cell::{Cell, RefCell};
use std::fmt::Write as _;
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;
use std::rc::Rc;

/// what the eviction callback shares with the driver
#[derive(Default)]
struct Log {
    clearing: bool,
    /// the lines not yet written
    out: String,
    held: Vec<String>,
}

fn note(log: &Rc<RefCell<Log>>) -> corpus::lru::Evicted {
    let log = Rc::clone(log);
    Box::new(move |key, value| {
        let mut log = log.borrow_mut();
        if log.clearing {
            log.held.push(format!("evict {key} {value}"));
        } else {
            let _ = writeln!(log.out, "evict {key} {value}");
        }
    })
}

fn number<T: std::str::FromStr>(s: &str) -> Result<T, String> {
    s.parse().map_err(|_| format!("bad number {s:?}"))
}

fn script(path: &str) -> Result<(), String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{path}: {e}"))?;
    let log = Rc::new(RefCell::new(Log::default()));
    let mut c = Cache::new(0);
    let mut stdout = BufWriter::new(io::stdout().lock());
    for line in text.split('\n') {
        let f: Vec<&str> = line.split('\t').collect();
        match f[..] {
            ["new", n] => c = Cache::new(number(n)?),
            ["cb", "on"] => c.on_evicted = Some(note(&log)),
            ["cb", _] => c.on_evicted = None,
            ["add", key, value] => c.add(key, value),
            ["get", key] => {
                if let Some(v) = c.get(key) {
                    let _ = writeln!(log.borrow_mut().out, "hit {v}");
                } else {
                    log.borrow_mut().out.push_str("miss\n");
                }
            }
            ["remove", key] => c.remove(key),
            ["oldest"] => c.remove_oldest(),
            ["len"] => {
                let _ = writeln!(log.borrow_mut().out, "len {}", c.len());
            }
            ["clear"] => {
                log.borrow_mut().clearing = true;
                c.clear();
                let log = &mut *log.borrow_mut();
                log.clearing = false;
                log.held.sort_unstable();
                for h in log.held.drain(..) {
                    let _ = writeln!(log.out, "{h}");
                }
            }
            [""] => {}
            _ => return Err(format!("unknown operation {line:?}")),
        }
        let mut log = log.borrow_mut();
        stdout
            .write_all(log.out.as_bytes())
            .map_err(|e| e.to_string())?;
        log.out.clear();
    }
    stdout.flush().map_err(|e| e.to_string())
}

fn next(s: &mut u64) -> u64 {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    *s
}

fn bench(ops: u64, cap: i64, keys: u64) {
    let base = "abcdefgh".repeat(1024);
    let mut s = 88_172_645_463_325_252;
    let evicted = Rc::new(Cell::new(0_u64));
    let (mut hits, mut misses, mut bytes) = (0_u64, 0_u64, 0_usize);
    let mut c = Cache::new(cap);
    let count = Rc::clone(&evicted);
    c.on_evicted = Some(Box::new(move |_, _| count.set(count.get() + 1)));
    let mut key = String::new();
    for _ in 0..ops {
        let r = next(&mut s);
        let r2 = next(&mut s);
        key.clear();
        let _ = write!(key, "k{}", r % keys);
        let sel = (r >> 32) % 16;
        let most = if r2.is_multiple_of(64) { 8193 } else { 257 };
        #[allow(clippy::cast_possible_truncation)] // under 8193
        let value = &base[..((r2 >> 8) % most) as usize];
        if sel == 0 {
            c.remove(&key);
        } else if sel == 1 {
            c.add(&key, value);
        } else if let Some(v) = c.get(&key) {
            hits += 1;
            bytes += v.len();
        } else {
            misses += 1;
            c.add(&key, value);
        }
    }
    println!(
        "hits {hits} misses {misses} evicted {} len {} bytes {bytes}",
        evicted.get(),
        c.len()
    );
}

fn run(args: &[String]) -> Result<(), String> {
    match args {
        [_, mode, ops, cap, keys] if mode == "bench" => {
            bench(number(ops)?, number(cap)?, number(keys)?);
            Ok(())
        }
        [_, path] => script(path),
        _ => Err("usage: lru_dump SCRIPT | lru_dump bench OPS CAP KEYS".to_owned()),
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    match run(&args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("lru_dump: {e}");
            ExitCode::from(2)
        }
    }
}
