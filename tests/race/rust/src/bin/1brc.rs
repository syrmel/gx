// 1brc [-j WORKERS] FILE: the One Billion Row Challenge, as 1brc.go. The file
// is mapped; each of WORKERS threads (default 1) scans the lines that start in
// its share into a map of its own (keyed by the name's bytes in the mapping,
// tenths as integers); main merges them.
use hashbrown::HashMap;
use std::io::Write;
use std::os::fd::AsRawFd;

extern "C" {
    fn mmap(addr: *mut u8, len: usize, prot: i32, flags: i32, fd: i32, off: i64) -> *mut u8;
}
const PROT_READ: i32 = 1;
const MAP_PRIVATE: i32 = 2;

#[derive(Clone, Copy)]
struct Stat {
    min: i64,
    max: i64,
    sum: i64,
    n: i64,
}

fn line_start(data: &[u8], mut p: usize) -> usize {
    while p > 0 && p < data.len() && data[p - 1] != b'\n' {
        p += 1;
    }
    p
}

fn work(mut data: &[u8]) -> HashMap<&[u8], Stat> {
    let mut m: HashMap<&[u8], Stat> = HashMap::new();
    while let Some(semi) = data.iter().position(|&c| c == b';') {
        let name = &data[..semi];
        let mut j = semi + 1;
        let neg = j < data.len() && data[j] == b'-';
        if neg {
            j += 1;
        }
        let mut t: i64 = 0;
        while j < data.len() && data[j] != b'\n' {
            if data[j] != b'.' {
                t = t * 10 + i64::from(data[j] - b'0');
            }
            j += 1;
        }
        if neg {
            t = -t;
        }
        let s = m.entry(name).or_insert(Stat { min: t, max: t, sum: 0, n: 0 });
        s.min = s.min.min(t);
        s.max = s.max.max(t);
        s.sum += t;
        s.n += 1;
        if j >= data.len() {
            break;
        }
        data = &data[j + 1..];
    }
    m
}

fn tenths(t: i64) -> String {
    let (a, sign) = if t < 0 { (-t, "-") } else { (t, "") };
    format!("{}{}.{}", sign, a / 10, a % 10)
}

// floor(sum / n + 0.5): the mean in tenths, rounded half up
fn mean(sum: i64, n: i64) -> i64 {
    (2 * sum + n).div_euclid(2 * n)
}

fn die(msg: impl std::fmt::Display, status: i32) -> ! {
    eprintln!("{}", msg);
    std::process::exit(status);
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let (workers, path) = match args.as_slice() {
        [path] => (1, path),
        [j, n, path] if j == "-j" => (n.parse().unwrap_or(0), path),
        _ => die("usage: 1brc [-j WORKERS] FILE", 2),
    };
    if workers < 1 {
        die("usage: 1brc [-j WORKERS] FILE", 2);
    }
    let f = std::fs::File::open(path).unwrap_or_else(|e| die(e, 1));
    let len = f.metadata().unwrap_or_else(|e| die(e, 1)).len() as usize;
    let data: &[u8] = if len == 0 {
        &[]
    } else {
        // SAFETY: a private read-only mapping of len bytes of an open file,
        // never unmapped; nothing writes the file while this runs
        unsafe {
            let p = mmap(std::ptr::null_mut(), len, PROT_READ, MAP_PRIVATE, f.as_raw_fd(), 0);
            if p as isize == -1 {
                die(std::io::Error::last_os_error(), 1);
            }
            std::slice::from_raw_parts(p, len)
        }
    };
    let share = data.len() / workers;
    let parts: Vec<HashMap<&[u8], Stat>> = std::thread::scope(|scope| {
        let handles: Vec<_> = (0..workers)
            .map(|i| {
                let lo = line_start(data, share * i);
                let hi = if i < workers - 1 { line_start(data, share * (i + 1)) } else { data.len() };
                scope.spawn(move || work(&data[lo..hi]))
            })
            .collect();
        handles.into_iter().map(|h| h.join().expect("a worker panicked")).collect()
    });
    let mut all: HashMap<&[u8], Stat> = HashMap::new();
    for part in parts {
        for (name, s) in part {
            all.entry(name)
                .and_modify(|m| {
                    m.min = m.min.min(s.min);
                    m.max = m.max.max(s.max);
                    m.sum += s.sum;
                    m.n += s.n;
                })
                .or_insert(s);
        }
    }
    let mut names: Vec<&[u8]> = all.keys().copied().collect();
    names.sort_unstable();
    let mut w = std::io::BufWriter::new(std::io::stdout().lock());
    let mut out = || -> std::io::Result<()> {
        w.write_all(b"{")?;
        for (i, name) in names.iter().enumerate() {
            let s = &all[name];
            if i > 0 {
                w.write_all(b", ")?;
            }
            w.write_all(name)?;
            write!(w, "={}/{}/{}", tenths(s.min), tenths(mean(s.sum, s.n)), tenths(s.max))?;
        }
        w.write_all(b"}\n")?;
        w.flush()
    };
    out().unwrap_or_else(|e| die(e, 1));
}
