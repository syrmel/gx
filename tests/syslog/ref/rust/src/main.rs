// A syslog collector: the core of examples/gsyslog in Rust, standard library
// only (no crates: no tokio, no signal-hook; threads, a bounded channel, and
// signal(2) declared by hand). UDP, Unix datagram and TCP in, RFC 5424 and 3164
// parsed, one line out per message into one file, a queue bounded in messages
// and in bytes that drops what doesn't fit and counts it, SIGTERM draining the
// queue. Not here: filters, rotation, a sink that recovers (see
// tests/syslog/ref/README.md).
// Usage, as gsyslog's: -o FILE [-u PORT] [-s PATH] [-t PORT] [-q N] [-Q BYTES]
// [-m BYTES] [-c N] [-T TIME] | -o FILE -F FILE|-

mod syslog;

use std::fs::{File, OpenOptions};
use std::io::{BufRead, BufReader, BufWriter, ErrorKind, Read, Write};
use std::net::{TcpListener, UdpSocket};
use std::os::unix::fs::FileTypeExt;
use std::os::unix::net::UnixDatagram;
use std::process::exit;
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering::Relaxed};
use std::sync::mpsc::{sync_channel, RecvTimeoutError, SyncSender, TrySendError};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

static STOP: AtomicBool = AtomicBool::new(false);

extern "C" {
    fn signal(signum: i32, handler: usize) -> usize;
}
extern "C" fn on_signal(_: i32) {
    STOP.store(true, Relaxed);
}

struct Cfg {
    udp: i64,
    tcp: i64,
    unix: String,
    out: String,
    from: String,
    stamp: String,
    qcap: usize,
    qbytes: i64,
    max: usize,
    conns: i64,
}

#[derive(Default)]
struct Stats {
    received: AtomicI64,
    unparsed: AtomicI64,
    written: AtomicI64,
    dropped_queue: AtomicI64,
    dropped_sink: AtomicI64,
    dropped_toolong: AtomicI64,
    dropped_shutdown: AtomicI64,
    tcp_refused: AtomicI64,
    sink_errors: AtomicI64,
    conns: AtomicI64,
    qbytes: AtomicI64,
    qlen: AtomicI64,
}

struct Shared {
    cfg: Cfg,
    st: Stats,
}

// days since 1970-01-01 to a civil date (Howard Hinnant's algorithm)
fn civil(days: i64) -> (i64, i64, i64) {
    let z = days + 719468;
    let era = if z >= 0 { z } else { z - 146096 } / 146097;
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (if m <= 2 { y + 1 } else { y }, m, d)
}

impl Shared {
    fn now(&self) -> String {
        if !self.cfg.stamp.is_empty() {
            return self.cfg.stamp.clone();
        }
        let secs = SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0);
        let (y, mo, d) = civil(secs.div_euclid(86400));
        let t = secs.rem_euclid(86400);
        format!("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", y, mo, d, t / 3600, t % 3600 / 60, t % 60)
    }

    // takes a message: parsed, written as a line and queued, or dropped if the
    // queue is full (wait: it waits instead, for a replay)
    fn submit(&self, tx: &SyncSender<Vec<u8>>, raw: &[u8], wait: bool) {
        let st = &self.st;
        st.received.fetch_add(1, Relaxed);
        let e = syslog::parse(raw);
        if e.unparsed {
            st.unparsed.fetch_add(1, Relaxed);
        }
        let line = syslog::format(&e, &self.now());
        let n = line.len() as i64;
        if wait {
            st.qbytes.fetch_add(n, Relaxed);
            st.qlen.fetch_add(1, Relaxed);
            let _ = tx.send(line);
            return;
        }
        if st.qbytes.load(Relaxed) + n > self.cfg.qbytes {
            st.dropped_queue.fetch_add(1, Relaxed);
            return;
        }
        st.qbytes.fetch_add(n, Relaxed);
        st.qlen.fetch_add(1, Relaxed);
        match tx.try_send(line) {
            Ok(()) => {}
            Err(TrySendError::Full(_)) | Err(TrySendError::Disconnected(_)) => {
                st.qbytes.fetch_sub(n, Relaxed);
                st.qlen.fetch_sub(1, Relaxed);
                st.dropped_queue.fetch_add(1, Relaxed);
            }
        }
    }

    fn toolong(&self) {
        self.st.received.fetch_add(1, Relaxed);
        self.st.dropped_toolong.fetch_add(1, Relaxed);
    }
}

fn is_quiet(e: &std::io::Error) -> bool {
    matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted)
}

fn udp_loop(sh: Arc<Shared>, tx: SyncSender<Vec<u8>>, sock: UdpSocket) {
    let mut buf = vec![0u8; sh.cfg.max + 1];
    sock.set_read_timeout(Some(Duration::from_millis(100))).ok();
    while !STOP.load(Relaxed) {
        match sock.recv_from(&mut buf) {
            Ok((n, _)) if n > sh.cfg.max => sh.toolong(),
            Ok((n, _)) => sh.submit(&tx, &buf[..n], false),
            Err(ref e) if is_quiet(e) => {}
            Err(_) => return,
        }
    }
}

fn unix_loop(sh: Arc<Shared>, tx: SyncSender<Vec<u8>>, sock: UnixDatagram) {
    let mut buf = vec![0u8; sh.cfg.max + 1];
    sock.set_read_timeout(Some(Duration::from_millis(100))).ok();
    while !STOP.load(Relaxed) {
        match sock.recv(&mut buf) {
            Ok(n) if n > sh.cfg.max => sh.toolong(),
            Ok(n) => sh.submit(&tx, &buf[..n], false),
            Err(ref e) if is_quiet(e) => {}
            Err(_) => return,
        }
    }
}

fn connection(sh: Arc<Shared>, tx: SyncSender<Vec<u8>>, mut s: std::net::TcpStream) {
    s.set_read_timeout(Some(Duration::from_millis(100))).ok();
    let max = sh.cfg.max;
    let mut buf: Vec<u8> = Vec::new();
    let mut chunk = vec![0u8; 65536];
    let mut last = Instant::now();
    let mut skipping = false; // the rest of a line over the limit is being skipped
    'conn: while !STOP.load(Relaxed) {
        match s.read(&mut chunk) {
            Ok(0) => {
                // the end of the input: what is left is a last line with no newline
                if !buf.is_empty() {
                    if buf.len() > max {
                        sh.toolong();
                    } else {
                        sh.submit(&tx, &buf, false);
                    }
                }
                break;
            }
            Ok(n) => {
                last = Instant::now();
                let mut data = &chunk[..n];
                if skipping {
                    match data.iter().position(|&c| c == b'\n') {
                        Some(p) => {
                            skipping = false;
                            data = &data[p + 1..];
                        }
                        None => continue,
                    }
                }
                buf.extend_from_slice(data);
                let mut start = 0;
                while let Some(pos) = buf[start..].iter().position(|&c| c == b'\n') {
                    if pos > max {
                        sh.toolong();
                        start += pos + 1; // that line is skipped; the next one is read
                        continue;
                    }
                    // as gsyslog's connection reads a line: without its newline and one \r before it
                    let mut end = start + pos;
                    if pos > 0 && buf[end - 1] == b'\r' {
                        end -= 1;
                    }
                    sh.submit(&tx, &buf[start..end], false);
                    start += pos + 1;
                }
                buf.drain(..start);
                if buf.len() > max {
                    sh.toolong(); // a partial line already over the limit: its rest is skipped
                    buf.clear();
                    skipping = true;
                }
            }
            Err(ref e) if is_quiet(e) => {
                if last.elapsed() > Duration::from_secs(60) {
                    if !buf.is_empty() {
                        sh.submit(&tx, &buf, false); // a line left unfinished: the last message
                    }
                    break;
                }
            }
            Err(_) => break,
        }
    }
    sh.st.conns.fetch_sub(1, Relaxed);
}

fn listener(sh: Arc<Shared>, tx: SyncSender<Vec<u8>>, ln: TcpListener) {
    ln.set_nonblocking(true).ok();
    let mut handles = Vec::new();
    while !STOP.load(Relaxed) {
        match ln.accept() {
            Ok((s, _)) => {
                if sh.st.conns.load(Relaxed) >= sh.cfg.conns {
                    sh.st.tcp_refused.fetch_add(1, Relaxed);
                    continue;
                }
                s.set_nonblocking(false).ok();
                sh.st.conns.fetch_add(1, Relaxed);
                let (sh2, tx2) = (sh.clone(), tx.clone());
                handles.push(thread::spawn(move || connection(sh2, tx2, s)));
            }
            Err(ref e) if is_quiet(e) => thread::sleep(Duration::from_millis(20)),
            Err(_) => break,
        }
    }
    for h in handles {
        let _ = h.join();
    }
}

// -F: the lines of a file, each waited for
fn replay(sh: &Shared, tx: &SyncSender<Vec<u8>>) -> bool {
    let input: Box<dyn Read> = if sh.cfg.from == "-" {
        Box::new(std::io::stdin())
    } else {
        Box::new(File::open(&sh.cfg.from).expect("open"))
    };
    let mut r = BufReader::with_capacity(1 << 20, input);
    let mut line = Vec::new();
    loop {
        line.clear();
        match r.read_until(b'\n', &mut line) {
            Ok(0) | Err(_) => return true,
            Ok(_) => {}
        }
        if line.len() > sh.cfg.max + 1 {
            // -m counts the message, not its newline; a line over it ends the replay, as gsyslog's reader does
            eprintln!("gsyslog: {}: after {} lines: a line longer than {} bytes; raise -m", sh.cfg.from, sh.st.received.load(Relaxed), sh.cfg.max);
            return false;
        }
        sh.submit(tx, &line, true);
    }
}

// drains the queue into the file until it is closed and empty, or until abort
fn writer(sh: Arc<Shared>, rx: std::sync::mpsc::Receiver<Vec<u8>>, f: File, abort: Arc<AtomicBool>, done: Arc<AtomicBool>) {
    let st = &sh.st;
    let mut w = BufWriter::with_capacity(65536, f);
    let mut pending = 0i64;
    let mut failed = false;
    let flush = |w: &mut BufWriter<File>, pending: &mut i64, failed: &mut bool| {
        if *pending == 0 {
            return;
        }
        if *failed || w.flush().is_err() {
            if !*failed {
                st.sink_errors.fetch_add(1, Relaxed);
            }
            *failed = true;
            st.dropped_sink.fetch_add(*pending, Relaxed);
        } else {
            st.written.fetch_add(*pending, Relaxed);
        }
        *pending = 0;
    };
    loop {
        if abort.load(Relaxed) {
            st.dropped_shutdown.fetch_add(st.qlen.load(Relaxed), Relaxed);
            break;
        }
        match rx.recv_timeout(Duration::from_millis(100)) {
            Ok(line) => {
                st.qbytes.fetch_sub(line.len() as i64, Relaxed);
                st.qlen.fetch_sub(1, Relaxed);
                if failed {
                    st.dropped_sink.fetch_add(1, Relaxed);
                    continue;
                }
                if w.write_all(&line).and_then(|_| w.write_all(b"\n")).is_err() {
                    if !failed {
                        st.sink_errors.fetch_add(1, Relaxed);
                    }
                    failed = true;
                    st.dropped_sink.fetch_add(pending + 1, Relaxed);
                    pending = 0;
                } else {
                    pending += 1;
                }
            }
            Err(RecvTimeoutError::Timeout) => flush(&mut w, &mut pending, &mut failed),
            Err(RecvTimeoutError::Disconnected) => break,
        }
    }
    flush(&mut w, &mut pending, &mut failed);
    done.store(true, Relaxed);
}

fn usage() -> ! {
    eprintln!("usage: gsyslog -o FILE [-u PORT] [-s PATH] [-t PORT] [-q N] [-Q BYTES] [-m BYTES] [-c N] [-T TIME]");
    eprintln!("       gsyslog -o FILE -F FILE|-");
    exit(2);
}

fn fatal(msg: String) -> ! {
    eprintln!("gsyslog: {}", msg);
    exit(1);
}

fn parse_args() -> Cfg {
    let mut c = Cfg { udp: -1, tcp: -1, unix: String::new(), out: String::new(), from: String::new(), stamp: String::new(), qcap: 4096, qbytes: 16 << 20, max: 8192, conns: 1000 };
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        let v = args.next().unwrap_or_else(|| usage());
        let n = v.parse::<i64>().unwrap_or(-1);
        match a.as_str() {
            "-u" if (0..=65535).contains(&n) => c.udp = n,
            "-t" if (0..=65535).contains(&n) => c.tcp = n,
            "-s" => c.unix = v,
            "-o" => c.out = v,
            "-F" => c.from = v,
            "-T" => c.stamp = v,
            "-q" if n >= 1 => c.qcap = n as usize,
            "-Q" if n >= 1 => c.qbytes = n,
            "-m" if (1..=65535).contains(&n) => c.max = n as usize,
            "-c" if n >= 1 => c.conns = n,
            _ => usage(),
        }
    }
    let listening = c.udp >= 0 || !c.unix.is_empty() || c.tcp >= 0;
    if c.out.is_empty() || listening == !c.from.is_empty() {
        usage();
    }
    c
}

fn main() {
    let cfg = parse_args();
    let f = OpenOptions::new().append(true).create(true).open(&cfg.out).unwrap_or_else(|e| fatal(e.to_string()));
    if !cfg.from.is_empty() && cfg.from != "-" {
        File::open(&cfg.from).unwrap_or_else(|e| fatal(e.to_string()));
    }
    unsafe {
        signal(2, on_signal as extern "C" fn(i32) as usize);
        signal(15, on_signal as extern "C" fn(i32) as usize);
    }
    let (tx, rx) = sync_channel::<Vec<u8>>(cfg.qcap);
    let mut udps = Vec::new();
    let mut unixes = Vec::new();
    let mut tcps = Vec::new();
    let mut sock_path = String::new();
    if cfg.udp >= 0 {
        let s = UdpSocket::bind(("::", cfg.udp as u16)).or_else(|_| UdpSocket::bind(("0.0.0.0", cfg.udp as u16))).unwrap_or_else(|e| fatal(e.to_string()));
        eprintln!("gsyslog: udp port {}", s.local_addr().unwrap().port());
        udps.push(s);
    }
    if !cfg.unix.is_empty() {
        if let Ok(m) = std::fs::symlink_metadata(&cfg.unix) {
            if !m.file_type().is_socket() {
                fatal(format!("listen on {}: file exists", cfg.unix));
            }
            let _ = std::fs::remove_file(&cfg.unix);
        }
        let s = UnixDatagram::bind(&cfg.unix).unwrap_or_else(|e| fatal(e.to_string()));
        eprintln!("gsyslog: unix {}", cfg.unix);
        sock_path = cfg.unix.clone();
        unixes.push(s);
    }
    if cfg.tcp >= 0 {
        let l = TcpListener::bind(("::", cfg.tcp as u16)).or_else(|_| TcpListener::bind(("0.0.0.0", cfg.tcp as u16))).unwrap_or_else(|e| fatal(e.to_string()));
        eprintln!("gsyslog: tcp port {}", l.local_addr().unwrap().port());
        tcps.push(l);
    }

    let replaying = !cfg.from.is_empty();
    let sh = Arc::new(Shared { cfg, st: Stats::default() });
    let abort = Arc::new(AtomicBool::new(false));
    let done = Arc::new(AtomicBool::new(false));
    let wh = {
        let (sh, abort, done) = (sh.clone(), abort.clone(), done.clone());
        thread::spawn(move || writer(sh, rx, f, abort, done))
    };

    let mut replay_ok = true;
    if replaying {
        replay_ok = replay(&sh, &tx);
    } else {
        let mut hs = Vec::new();
        for s in udps {
            let (sh, tx) = (sh.clone(), tx.clone());
            hs.push(thread::spawn(move || udp_loop(sh, tx, s)));
        }
        for s in unixes {
            let (sh, tx) = (sh.clone(), tx.clone());
            hs.push(thread::spawn(move || unix_loop(sh, tx, s)));
        }
        for l in tcps {
            let (sh, tx) = (sh.clone(), tx.clone());
            hs.push(thread::spawn(move || listener(sh, tx, l)));
        }
        while !STOP.load(Relaxed) {
            thread::sleep(Duration::from_millis(50));
        }
        for h in hs {
            let _ = h.join();
        }
    }
    drop(tx); // the writer drains what is queued, then sees the end
    let t0 = Instant::now();
    while !done.load(Relaxed) && t0.elapsed() < Duration::from_secs(5) {
        thread::sleep(Duration::from_millis(10));
    }
    if !done.load(Relaxed) {
        abort.store(true, Relaxed);
    }
    let _ = wh.join();
    if !sock_path.is_empty() {
        let _ = std::fs::remove_file(&sock_path);
    }
    let s = &sh.st;
    eprintln!(
        "gsyslog: received={} unparsed={} filtered=0 written={} dropped_queue={} dropped_sink={} dropped_toolong={} dropped_shutdown={} tcp_refused={} rotations=0 sink_errors={}",
        s.received.load(Relaxed), s.unparsed.load(Relaxed), s.written.load(Relaxed), s.dropped_queue.load(Relaxed), s.dropped_sink.load(Relaxed),
        s.dropped_toolong.load(Relaxed), s.dropped_shutdown.load(Relaxed), s.tcp_refused.load(Relaxed), s.sink_errors.load(Relaxed)
    );
    if !replay_ok {
        exit(1);
    }
}
