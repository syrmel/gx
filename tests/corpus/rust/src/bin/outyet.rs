//! `outyet [-http ADDR] [-poll DURATION] [-version V] [-url BASE]`, the
//! counterpart of tests/corpus/outyet/outyet.gx.

use corpus::outyet::{parse_duration, Server, Vars, BASE_CHANGE_URL};
use corpus::outyet_http as http;
use std::net::TcpListener;
use std::process::ExitCode;
use std::sync::Arc;
use std::thread;
use std::time::Duration;

struct Flags {
    addr: String,
    poll: Duration,
    version: String,
    base: String,
}

/// `-name value` and `-name=value`, with one dash or two
fn flags(mut args: impl Iterator<Item = String>) -> Result<Flags, String> {
    let mut f = Flags {
        addr: "localhost:8080".to_owned(),
        poll: Duration::from_secs(5),
        version: "1.4".to_owned(),
        base: BASE_CHANGE_URL.to_owned(),
    };
    while let Some(a) = args.next() {
        let name = a
            .strip_prefix('-')
            .ok_or_else(|| format!("unexpected argument {a}"))?;
        let name = name.strip_prefix('-').unwrap_or(name);
        let (name, value) = match name.split_once('=') {
            Some((n, v)) => (n, v.to_owned()),
            None => (
                name,
                args.next()
                    .ok_or_else(|| format!("flag needs an argument: {a}"))?,
            ),
        };
        match name {
            "http" => f.addr = value,
            "poll" => f.poll = parse_duration(&value)?,
            "version" => f.version = value,
            "url" => f.base = value,
            _ => return Err(format!("flag provided but not defined: {a}")),
        }
    }
    Ok(f)
}

fn main() -> ExitCode {
    let f = match flags(std::env::args().skip(1)) {
        Ok(f) => f,
        Err(e) => {
            eprintln!("outyet: {e}");
            return ExitCode::from(2);
        }
    };
    // every address, as the G port (its library has no choice)
    let port = f
        .addr
        .rsplit_once(':')
        .and_then(|(_, p)| p.parse::<u16>().ok());
    let Some(port) = port else {
        eprintln!("outyet: missing port in address {}", f.addr);
        return ExitCode::FAILURE;
    };
    let listener = match TcpListener::bind(("0.0.0.0", port)) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("outyet: {e}");
            return ExitCode::FAILURE;
        }
    };
    let server = Arc::new(Server::new(&f.version, &f.base, f.poll));
    let vars = Arc::new(Vars::default());
    let (polled, counted) = (Arc::clone(&server), Arc::clone(&vars));
    thread::spawn(move || polled.poll(&counted));
    eprintln!("serving http://{}", f.addr);
    http::serve(&listener, move |r| server.handle(&vars, r));
    ExitCode::SUCCESS
}
