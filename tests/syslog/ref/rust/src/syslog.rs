// The syslog parser and formatter of examples/gsyslog/syslog.gx, in Rust: the
// same rules, so the same output for any bytes (tests/syslog/refcheck.sh
// compares them). Bytes, not str: a message is whatever was sent.

pub struct Entry<'a> {
    pub fac: usize,
    pub sev: usize,
    pub host: &'a [u8],
    pub app: &'a [u8],
    pub pid: &'a [u8],
    pub msg: &'a [u8],
    pub unparsed: bool,
}

const FACILITIES: [&str; 24] = [
    "kern", "user", "mail", "daemon", "auth", "syslog", "lpr", "news", "uucp", "cron", "authpriv",
    "ftp", "ntp", "audit", "alert", "clock", "local0", "local1", "local2", "local3", "local4",
    "local5", "local6", "local7",
];
const SEVERITIES: [&str; 8] = ["emerg", "alert", "crit", "err", "warning", "notice", "info", "debug"];
const MONTHS: [&[u8]; 12] = [
    b"Jan", b"Feb", b"Mar", b"Apr", b"May", b"Jun", b"Jul", b"Aug", b"Sep", b"Oct", b"Nov", b"Dec",
];
const MAX_HOST: usize = 255;
const MAX_APP: usize = 48;
const MAX_PROCID: usize = 128;
const MAX_MSGID: usize = 32;
const HEX: &[u8; 16] = b"0123456789abcdef";

fn raw_entry(raw: &[u8]) -> Entry<'_> {
    Entry { fac: 1, sev: 5, host: b"", app: b"", pid: b"", msg: raw, unparsed: true }
}

// strips one trailing newline, and a carriage return before it
fn chomp(s: &[u8]) -> &[u8] {
    let mut n = s.len();
    if n > 0 && s[n - 1] == b'\n' {
        n -= 1;
    }
    if n > 0 && s[n - 1] == b'\r' {
        n -= 1;
    }
    &s[..n]
}

fn token_ok(s: &[u8], max: usize) -> bool {
    !s.is_empty() && s.len() <= max && s.iter().all(|&c| c > 32 && c < 127)
}

fn nil_or(s: &[u8]) -> &[u8] {
    if s == b"-" {
        b""
    } else {
        s
    }
}

// the first space-separated word of s and what follows the space
fn word(s: &[u8]) -> (&[u8], &[u8], bool) {
    match s.iter().position(|&c| c == b' ') {
        Some(i) => (&s[..i], &s[i + 1..], true),
        None => (s, b"", false),
    }
}

// the length of the structured data at the start of s ("-" or [..][..]), or None
fn sd_len(s: &[u8]) -> Option<usize> {
    if s.is_empty() {
        return None;
    }
    if s[0] == b'-' {
        return Some(1);
    }
    let mut i = 0;
    while i < s.len() && s[i] == b'[' {
        i += 1;
        loop {
            if i >= s.len() {
                return None;
            }
            let c = s[i];
            if c == b'\\' {
                i += 2;
                continue;
            }
            if c == b']' {
                i += 1;
                break;
            }
            i += 1;
        }
    }
    if i == 0 {
        None
    } else {
        Some(i)
    }
}

fn parse_5424(pri: usize, rest: &[u8]) -> Entry<'_> {
    let (ts, r1, ok1) = word(rest);
    let (host, r2, ok2) = word(r1);
    let (app, r3, ok3) = word(r2);
    let (pid, r4, ok4) = word(r3);
    let (msgid, r5, _) = word(r4);
    if !(ok1 && ok2 && ok3 && ok4) {
        return raw_entry(b"");
    }
    if !token_ok(ts, 40)
        || !token_ok(host, MAX_HOST)
        || !token_ok(app, MAX_APP)
        || !token_ok(pid, MAX_PROCID)
        || !token_ok(msgid, MAX_MSGID)
    {
        return raw_entry(b"");
    }
    let n = match sd_len(r5) {
        Some(n) => n,
        None => return raw_entry(b""),
    };
    let mut msg: &[u8] = b"";
    if n < r5.len() {
        if r5[n] != b' ' {
            return raw_entry(b"");
        }
        msg = &r5[n + 1..];
        if msg.starts_with(b"\xEF\xBB\xBF") {
            msg = &msg[3..];
        }
    }
    Entry { fac: pri / 8, sev: pri % 8, host: nil_or(host), app: nil_or(app), pid: nil_or(pid), msg, unparsed: false }
}

fn digits(s: &[u8], from: usize, n: usize) -> bool {
    from + n <= s.len() && s[from..from + n].iter().all(|c| c.is_ascii_digit())
}

// "Nov  5 23:10:00" at the start of s
fn stamp_3164(s: &[u8]) -> bool {
    if s.len() < 15 {
        return false;
    }
    let month = MONTHS.iter().any(|m| s.starts_with(m));
    if !month || s[3] != b' ' || s[6] != b' ' || s[9] != b':' || s[12] != b':' {
        return false;
    }
    (s[4] == b' ' || (s[4] >= b'0' && s[4] <= b'3'))
        && digits(s, 5, 1)
        && digits(s, 7, 2)
        && digits(s, 10, 2)
        && digits(s, 13, 2)
}

// a first word that is a TAG, not a HOSTNAME: "sshd:" or "sshd[12]:" (glibc's syslog(3) and
// logger send no host). An IPv6 address ("fe80::") has colons inside: it stays a host.
fn is_tag_word(w: &[u8]) -> bool {
    w.len() >= 2 && w[w.len() - 1] == b':' && !w[..w.len() - 1].contains(&b':')
}

fn parse_3164(pri: usize, rest: &[u8]) -> Entry<'_> {
    let mut e = Entry { fac: pri / 8, sev: pri % 8, host: b"", app: b"", pid: b"", msg: rest, unparsed: false };
    if !stamp_3164(rest) {
        return e;
    }
    let r = &rest[15..];
    if r.is_empty() || r[0] != b' ' {
        e.msg = r;
        return e;
    }
    let r = &r[1..];
    let (host, mut after, ok) = word(r);
    if !ok {
        e.msg = r;
        return e;
    }
    if is_tag_word(host) {
        after = r; // no HOSTNAME: the first word is the TAG
    } else {
        if !token_ok(host, MAX_HOST) {
            return raw_entry(b"");
        }
        e.host = host;
    }
    let mut i = 0;
    while i < after.len() && i <= MAX_APP && after[i] != b':' && after[i] != b'[' && after[i] != b' ' {
        i += 1;
    }
    if i > MAX_APP || i == after.len() {
        e.msg = after;
        return e;
    }
    if after[i] == b' ' {
        e.msg = after;
        return e;
    }
    let tag = &after[..i];
    let mut j = i;
    if after[i] == b'[' {
        let close = match after.iter().position(|&c| c == b']') {
            Some(c) => c,
            None => {
                e.msg = after;
                return e;
            }
        };
        if (close as isize) - (i as isize) - 1 > MAX_PROCID as isize || close + 1 >= after.len() || after[close + 1] != b':' {
            e.msg = after;
            return e;
        }
        e.pid = &after[i + 1..close];
        j = close + 1;
    }
    e.app = tag;
    let mut m = &after[j + 1..];
    if !m.is_empty() && m[0] == b' ' {
        m = &m[1..];
    }
    e.msg = m;
    e
}

// the message in raw, read as 5424, else as 3164; one that is neither keeps
// all of raw, unparsed
pub fn parse(raw: &[u8]) -> Entry<'_> {
    let s = chomp(raw);
    if s.len() < 3 || s[0] != b'<' {
        return raw_entry(s);
    }
    let mut i = 1;
    let mut pri = 0usize;
    while i < s.len() && i <= 3 && s[i].is_ascii_digit() {
        pri = pri * 10 + (s[i] - b'0') as usize;
        i += 1;
    }
    if i >= s.len() || s[i] != b'>' || i == 1 || (s[1] == b'0' && i > 2) || pri > 191 {
        return raw_entry(s);
    }
    let rest = &s[i + 1..];
    let e = if rest.starts_with(b"1 ") { parse_5424(pri, &rest[2..]) } else { parse_3164(pri, rest) };
    if e.unparsed {
        return raw_entry(s);
    }
    e
}

// the length of the UTF-8 sequence at s[i] (a lead byte and its continuation
// bytes, not checked for overlong forms or surrogates), or 0 if there is none
fn utf8_len(s: &[u8], i: usize) -> usize {
    let c = s[i];
    let n = match c {
        0xC2..=0xDF => 1,
        0xE0..=0xEF => 2,
        0xF0..=0xF4 => 3,
        _ => 0,
    };
    if n == 0 || i + n >= s.len() {
        return 0;
    }
    for k in 1..=n {
        if s[i + k] & 0xC0 != 0x80 {
            return 0;
        }
    }
    n + 1
}

fn hexb(b: &mut Vec<u8>, c: u8) {
    b.extend_from_slice(b"\\x");
    b.push(HEX[(c >> 4) as usize]);
    b.push(HEX[(c & 15) as usize]);
}

// s with the bytes that could end or fake a line written as escapes: the
// control bytes, the backslash, and the C1 controls and U+2028/9 as UTF-8 (every
// byte of them), and a byte 0x80 to 0x9F that is no part of a UTF-8 sequence
fn esc(b: &mut Vec<u8>, s: &[u8]) {
    let mut i = 0;
    while i < s.len() {
        let c = s[i];
        if c >= 0x80 {
            let n = utf8_len(s, i);
            if n == 0 {
                if c < 0xA0 {
                    hexb(b, c);
                } else {
                    b.push(c);
                }
                i += 1;
                continue;
            }
            let bad = (c == 0xC2 && s[i + 1] < 0xA0)
                || (c == 0xE2 && s[i + 1] == 0x80 && (s[i + 2] == 0xA8 || s[i + 2] == 0xA9));
            for k in 0..n {
                if bad {
                    hexb(b, s[i + k]);
                } else {
                    b.push(s[i + k]);
                }
            }
            i += n;
            continue;
        }
        match c {
            b'\\' => b.extend_from_slice(b"\\\\"),
            b'\n' => b.extend_from_slice(b"\\n"),
            b'\r' => b.extend_from_slice(b"\\r"),
            b'\t' => b.extend_from_slice(b"\\t"),
            c if c < 32 || c == 127 => hexb(b, c),
            c => b.push(c),
        }
        i += 1;
    }
}

fn dash(b: &mut Vec<u8>, s: &[u8]) {
    if s.is_empty() {
        b.push(b'-');
    } else {
        esc(b, s);
    }
}

// "TIME HOST FACILITY.SEVERITY APP[PID]: MESSAGE" for e, at time recv
pub fn format(e: &Entry, recv: &str) -> Vec<u8> {
    let mut b = Vec::with_capacity(64 + e.msg.len());
    esc(&mut b, recv.as_bytes());
    b.push(b' ');
    dash(&mut b, e.host);
    b.push(b' ');
    b.extend_from_slice(FACILITIES[e.fac].as_bytes());
    b.push(b'.');
    b.extend_from_slice(SEVERITIES[e.sev].as_bytes());
    b.push(b' ');
    if e.unparsed {
        b.extend_from_slice(b"(unparsed)");
    } else {
        dash(&mut b, e.app);
        if !e.pid.is_empty() {
            b.push(b'[');
            esc(&mut b, e.pid);
            b.push(b']');
        }
    }
    b.extend_from_slice(b": ");
    esc(&mut b, e.msg);
    b
}
