//! The HTTP the Rust outyet needs and std doesn't have: a server with a thread
//! per connection and a client for a HEAD request. The counterpart of what the
//! G port takes from lib/http.gx and lib/net.gx, and counted on neither side
//! (tests/race/count.sh). Not what a Rust program would normally use: the
//! corpus allows no crates here.

use std::io::{self, BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::Arc;
use std::thread;
use std::time::Duration;

const MAX_LINE: u64 = 8192;
const MAX_HEADERS: usize = 100;
const MAX_BODY: u64 = 64 << 20;
const IDLE: Duration = Duration::from_secs(60);

pub struct Request {
    pub method: String,
    pub path: String,
}

pub struct Reply {
    pub status: u16,
    pub content_type: &'static str,
    pub body: Vec<u8>,
}

pub struct Response {
    pub status: u16,
    pub location: Option<String>,
}

fn invalid(what: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, what.to_owned())
}

/// A line without its end; `None` at the end of the input
fn line(r: &mut impl BufRead, buf: &mut Vec<u8>) -> io::Result<Option<()>> {
    buf.clear();
    if r.take(MAX_LINE).read_until(b'\n', buf)? == 0 {
        return Ok(None);
    }
    if buf.pop() != Some(b'\n') {
        return Err(invalid("a line cut short"));
    }
    if buf.last() == Some(&b'\r') {
        buf.pop();
    }
    Ok(Some(()))
}

/// The header lines up to the empty one, names in lower case
fn headers(r: &mut impl BufRead, buf: &mut Vec<u8>) -> io::Result<Vec<(String, String)>> {
    let mut all = Vec::new();
    loop {
        line(r, buf)?.ok_or_else(|| invalid("headers cut short"))?;
        if buf.is_empty() {
            return Ok(all);
        }
        if all.len() == MAX_HEADERS {
            return Err(invalid("too many headers"));
        }
        let text = String::from_utf8_lossy(buf);
        let (name, value) = text
            .split_once(':')
            .ok_or_else(|| invalid("a header without ':'"))?;
        all.push((name.to_ascii_lowercase(), value.trim().to_owned()));
    }
}

fn find<'a>(all: &'a [(String, String)], name: &str) -> Option<&'a str> {
    all.iter().find(|h| h.0 == name).map(|h| h.1.as_str())
}

const fn reason(status: u16) -> &'static str {
    match status {
        200 => "OK",
        400 => "Bad Request",
        _ => "Status",
    }
}

fn connection(stream: &TcpStream, handler: &dyn Fn(&Request) -> Reply) -> io::Result<()> {
    stream.set_read_timeout(Some(IDLE))?;
    stream.set_write_timeout(Some(IDLE))?;
    stream.set_nodelay(true)?;
    let mut reader = BufReader::new(stream);
    let mut writer = stream;
    let mut buf = Vec::new();
    let mut out = Vec::new();
    while line(&mut reader, &mut buf)?.is_some() {
        if buf.is_empty() {
            continue;
        }
        let first = String::from_utf8_lossy(&buf).into_owned();
        let mut words = first.split(' ');
        let (Some(method), Some(target), Some(version)) =
            (words.next(), words.next(), words.next())
        else {
            return Err(invalid("a bad request line"));
        };
        let all = headers(&mut reader, &mut buf)?;
        let length = match find(&all, "content-length") {
            Some(n) => n.parse::<u64>().map_err(|_| invalid("a bad length"))?,
            None => 0,
        };
        if length > MAX_BODY {
            return Err(invalid("a body too large"));
        }
        io::copy(&mut (&mut reader).take(length), &mut io::sink())?;
        let connection = find(&all, "connection").unwrap_or("").to_ascii_lowercase();
        // a chunked body isn't read, so the connection can't be used again
        let close = find(&all, "transfer-encoding").is_some()
            || if version == "HTTP/1.0" {
                !connection.contains("keep-alive")
            } else {
                connection.contains("close")
            };
        let request = Request {
            method: method.to_owned(),
            path: target.split('?').next().unwrap_or("").to_owned(),
        };
        let reply = handler(&request);
        out.clear();
        write!(
            out,
            "HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\n{}\r\n",
            reply.status,
            reason(reply.status),
            reply.content_type,
            reply.body.len(),
            if close { "Connection: close\r\n" } else { "" }
        )?;
        if request.method != "HEAD" {
            out.extend_from_slice(&reply.body);
        }
        writer.write_all(&out)?;
        if close {
            break;
        }
    }
    Ok(())
}

/// Serves `listener` until the process ends, a thread per connection.
pub fn serve<F>(listener: &TcpListener, handler: F)
where
    F: Fn(&Request) -> Reply + Send + Sync + 'static,
{
    let handler = Arc::new(handler);
    for stream in listener.incoming() {
        let Ok(stream) = stream else {
            thread::sleep(Duration::from_millis(5));
            continue;
        };
        let handler = Arc::clone(&handler);
        // a thread that can't be made drops its connection
        let _ = thread::Builder::new().spawn(move || {
            let _ = connection(&stream, handler.as_ref());
        });
    }
}

/// A HEAD request on a connection of its own.
///
/// # Errors
/// If the connection or the reply fails.
pub fn head(host: &str, port: u16, authority: &str, path: &str) -> io::Result<Response> {
    let mut stream = TcpStream::connect((host, port))?;
    write!(stream, "HEAD {path} HTTP/1.1\r\nHost: {authority}\r\n\r\n")?;
    let mut reader = BufReader::new(stream);
    let mut buf = Vec::new();
    line(&mut reader, &mut buf)?.ok_or_else(|| invalid("no response"))?;
    let first = String::from_utf8_lossy(&buf).into_owned();
    let mut words = first.split(' ');
    let status = match (words.next(), words.next()) {
        (Some(v), Some(s)) if v.starts_with("HTTP/1.") => {
            s.parse().map_err(|_| invalid("a bad status line"))?
        }
        _ => return Err(invalid("a bad status line")),
    };
    let all = headers(&mut reader, &mut buf)?;
    Ok(Response {
        status,
        location: find(&all, "location").map(str::to_owned),
    })
}
