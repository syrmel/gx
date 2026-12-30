//! Outyet is a web server that announces whether or not a particular Go
//! version has been tagged. A port to Rust of outyet/main.go (golang/example
//! 7f05d21), Copyright 2023 The Go Authors, BSD-style licence (the notice is
//! in THIRD-PARTY). The counterpart of tests/corpus/outyet/outyet.gx, with the
//! same differences from the original: plain http only, `-url` names the base
//! the version is appended to.

use crate::outyet_http::{self as http, Reply, Request};
use std::fmt::Write as _;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, PoisonError, RwLock};
use std::thread;
use std::time::Duration;

pub const BASE_CHANGE_URL: &str = "http://go.googlesource.com/go/+/";

/// Exported variables for monitoring the server, as a JSON object at
/// /debug/vars.
#[derive(Default)]
pub struct Vars {
    hit_count: AtomicU64,
    poll_count: AtomicU64,
    poll_error: Mutex<String>,
    poll_error_count: AtomicU64,
}

/// Serves the user interface and polls the remote repository for changes.
pub struct Server {
    version: String,
    url: String,
    period: Duration,
    yes: RwLock<bool>,
}

impl Server {
    #[must_use]
    pub fn new(version: &str, base: &str, period: Duration) -> Self {
        Self {
            version: version.to_owned(),
            url: format!("{base}go{version}"),
            period,
            yes: RwLock::new(false),
        }
    }

    /// Polls the change URL until the tag exists, sets `yes` and returns.
    pub fn poll(&self, vars: &Vars) {
        while !is_tagged(&self.url, vars) {
            thread::sleep(self.period);
        }
        *self.yes.write().unwrap_or_else(PoisonError::into_inner) = true;
    }

    /// The HTTP user interface
    pub fn handle(&self, vars: &Vars, r: &Request) -> Reply {
        if r.path == "/debug/vars" {
            return Reply {
                status: 200,
                content_type: "application/json; charset=utf-8",
                body: expvars(vars).into_bytes(),
            };
        }
        vars.hit_count.fetch_add(1, Ordering::Relaxed);
        let yes = *self.yes.read().unwrap_or_else(PoisonError::into_inner);
        Reply {
            status: 200,
            content_type: "text/html; charset=utf-8",
            body: page(&self.version, &self.url, yes),
        }
    }
}

struct Url<'a> {
    host: &'a str,
    port: u16,
    path: &'a str,
}

fn parse_url(url: &str) -> Result<Url<'_>, String> {
    let rest = url
        .strip_prefix("http://")
        .ok_or_else(|| format!("unsupported protocol scheme in {url}"))?;
    let at = rest.find('/').unwrap_or(rest.len());
    let (authority, path) = rest.split_at(at);
    let path = if path.is_empty() { "/" } else { path };
    let Some((host, port)) = authority.rsplit_once(':') else {
        return Ok(Url {
            host: authority,
            port: 80,
            path,
        });
    };
    let port = port.parse().map_err(|e| format!("bad port: {e}"))?;
    Ok(Url { host, port, path })
}

/// The status of a HEAD request to `url`, redirects followed
fn head(url: &str) -> Result<u16, String> {
    let mut at = url.to_owned();
    for _ in 0..10 {
        let u = parse_url(&at)?;
        let authority = if u.port == 80 {
            u.host.to_owned()
        } else {
            format!("{}:{}", u.host, u.port)
        };
        let r = http::head(u.host, u.port, &authority, u.path).map_err(|e| e.to_string())?;
        if !matches!(r.status, 301 | 302 | 303 | 307 | 308) {
            return Ok(r.status);
        }
        let Some(to) = r.location else {
            return Ok(r.status);
        };
        at = if to.starts_with('/') {
            format!("http://{authority}{to}")
        } else {
            to
        };
    }
    Err("stopped after 10 redirects".to_owned())
}

/// Whether a HEAD request to `url` returns 200 OK
fn is_tagged(url: &str, vars: &Vars) -> bool {
    vars.poll_count.fetch_add(1, Ordering::Relaxed);
    match head(url) {
        Ok(status) => status == 200,
        Err(e) => {
            eprintln!("{e}");
            *vars
                .poll_error
                .lock()
                .unwrap_or_else(PoisonError::into_inner) = e;
            vars.poll_error_count.fetch_add(1, Ordering::Relaxed);
            false
        }
    }
}

/// html/template's escaping of text and of a quoted attribute
fn escape_html(b: &mut Vec<u8>, s: &[u8]) {
    for &c in s {
        match c {
            0 => b.extend_from_slice("\u{fffd}".as_bytes()),
            b'"' => b.extend_from_slice(b"&#34;"),
            b'&' => b.extend_from_slice(b"&amp;"),
            b'\'' => b.extend_from_slice(b"&#39;"),
            b'+' => b.extend_from_slice(b"&#43;"),
            b'<' => b.extend_from_slice(b"&lt;"),
            b'>' => b.extend_from_slice(b"&gt;"),
            _ => b.push(c),
        }
    }
}

/// html/template's normalizing of a URL: what may not stand in one is
/// percent-encoded
fn normalize_url(s: &str) -> Vec<u8> {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    let s = s.as_bytes();
    let mut b = Vec::with_capacity(s.len());
    for (i, &c) in s.iter().enumerate() {
        let keep = c.is_ascii_alphanumeric()
            || b"!#$&*+,/:;=?@[]-._~".contains(&c)
            || (c == b'%'
                && matches!(s.get(i + 1..i + 3), Some(h) if h.iter().all(u8::is_ascii_hexdigit)));
        if keep {
            b.push(c);
        } else {
            b.extend_from_slice(&[b'%', HEX[usize::from(c >> 4)], HEX[usize::from(c & 15)]]);
        }
    }
    b
}

/// The page (the original's template)
fn page(version: &str, url: &str, yes: bool) -> Vec<u8> {
    let mut b = Vec::new();
    b.extend_from_slice(b"\n<!DOCTYPE html><html><body><center>\n\t<h2>Is Go ");
    escape_html(&mut b, version.as_bytes());
    b.extend_from_slice(b" out yet?</h2>\n\t<h1>\n\t");
    if yes {
        b.extend_from_slice(b"\n\t\t<a href=\"");
        escape_html(&mut b, &normalize_url(url));
        b.extend_from_slice(b"\">YES!</a>\n\t");
    } else {
        b.extend_from_slice(b"\n\t\tNo. :-(\n\t");
    }
    b.extend_from_slice(b"\n\t</h1>\n</center></body></html>\n");
    b
}

fn quote(s: &str) -> String {
    let mut q = String::from("\"");
    for c in s.chars() {
        match c {
            '"' | '\\' => q.extend(['\\', c]),
            c if c < ' ' => {
                let _ = write!(q, "\\u{:04x}", u32::from(c));
            }
            c => q.push(c),
        }
    }
    q.push('"');
    q
}

fn expvars(v: &Vars) -> String {
    let error = quote(&v.poll_error.lock().unwrap_or_else(PoisonError::into_inner));
    format!(
        "{{\n\"hitCount\": {},\n\"pollCount\": {},\n\"pollError\": {error},\n\"pollErrorCount\": {}\n}}\n",
        v.hit_count.load(Ordering::Relaxed),
        v.poll_count.load(Ordering::Relaxed),
        v.poll_error_count.load(Ordering::Relaxed)
    )
}

/// Go's duration syntax ("5s", "1m30s", "1.5h")
///
/// # Errors
/// If `text` is not one.
pub fn parse_duration(text: &str) -> Result<Duration, String> {
    let bad = || format!("invalid duration {text}");
    if text == "0" {
        return Ok(Duration::ZERO);
    }
    if text.is_empty() {
        return Err(bad());
    }
    let numeric = |c: char| c.is_ascii_digit() || c == '.';
    let mut seconds = 0.0;
    let mut rest = text;
    while !rest.is_empty() {
        let (n, after) = rest.split_at(rest.find(|c| !numeric(c)).unwrap_or(rest.len()));
        let n: f64 = n.parse().map_err(|_| bad())?;
        let (unit, after) = after.split_at(after.find(numeric).unwrap_or(after.len()));
        let scale = match unit {
            "ns" => 1e-9,
            "us" | "µs" => 1e-6,
            "ms" => 1e-3,
            "s" => 1.0,
            "m" => 60.0,
            "h" => 3600.0,
            _ => return Err(bad()),
        };
        seconds += n * scale;
        rest = after;
    }
    Duration::try_from_secs_f64(seconds).map_err(|_| bad())
}
