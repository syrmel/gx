//! The driver of tests/corpus/tinyexpr.sh for the Rust port, the counterpart
//! of tests/corpus/tinyexpr/dump.gx (`tests/corpus/ref/te_dump.c` prints the
//! same for the original).
//!
//! ```text
//! te_dump CONFIG FILE      CONFIG: default, from_right, nat_log or both
//! te_dump bench N FILE     every expression compiled, evaluated for 20
//!                          values of x and let go, N times over
//! ```

#![allow(clippy::many_single_char_names)] // arguments a to g

use bumpalo::Bump;
use corpus::tinyexpr::{compile, eval, Binding, Expr, Func, Options, Variable};
use std::cell::Cell;
use std::io::{self, BufWriter, Write};
use std::process::ExitCode;

fn f0() -> f64 {
    7.0
}
fn f1(a: f64) -> f64 {
    a * 2.0
}
fn f2(a: f64, b: f64) -> f64 {
    a - b * 3.0
}
fn f3(a: f64, b: f64, c: f64) -> f64 {
    a + 2.0 * b + 3.0 * c
}
fn f4(a: f64, b: f64, c: f64, d: f64) -> f64 {
    f3(a, b, c) + 4.0 * d
}
fn f5(a: f64, b: f64, c: f64, d: f64, e: f64) -> f64 {
    f4(a, b, c, d) + 5.0 * e
}
fn f6(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64) -> f64 {
    f5(a, b, c, d, e) + 6.0 * f
}
fn f7(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64) -> f64 {
    f6(a, b, c, d, e, f) + 7.0 * g
}

/// A value's bits, every NaN alike
fn bits(v: f64) -> u64 {
    if v.is_nan() {
        0x7ff8_0000_0000_0000
    } else {
        v.to_bits()
    }
}

struct Host {
    x: Cell<f64>,
    y: Cell<f64>,
    z: Cell<f64>,
}

impl Host {
    fn set(&self, x: f64, y: f64, z: f64) {
        self.x.set(x);
        self.y.set(y);
        self.z.set(z);
    }
}

fn show(out: &mut impl Write, n: &Expr, depth: usize, host: &Host) -> io::Result<()> {
    write!(out, "{:depth$}", "")?;
    match n {
        Expr::Constant(value) => writeln!(out, "C {:016x}", bits(*value)),
        Expr::Bound(v) => {
            let name = if std::ptr::eq(*v, &raw const host.x) {
                "x"
            } else if std::ptr::eq(*v, &raw const host.y) {
                "y"
            } else {
                "z"
            };
            writeln!(out, "V {name}")
        }
        Expr::Call { args, pure, .. } => {
            writeln!(out, "F{}{}", args.len(), if *pure { " pure" } else { "" })?;
            for a in args.iter() {
                show(out, a, depth + 1, host)?;
            }
            Ok(())
        }
    }
}

fn dump(
    out: &mut impl Write,
    lines: &[&[u8]],
    vars: &[Variable],
    host: &Host,
    opts: Options,
) -> io::Result<()> {
    let mut arena = Bump::new();
    for line in lines {
        arena.reset();
        host.set(2.0, 3.0, 5.0);
        match compile(line, vars, opts, &arena) {
            Err(e) => writeln!(out, "err {e}")?,
            Ok(root) => {
                writeln!(out, "err 0")?;
                show(out, &root, 0, host)?;
                writeln!(out, "= {:016x}", bits(eval(&root)))?;
                host.set(-1.5, 0.0, 1e300);
                writeln!(out, "= {:016x}", bits(eval(&root)))?;
                host.set(170.0, -0.0, 0.5);
                writeln!(out, "= {:016x}", bits(eval(&root)))?;
            }
        }
    }
    out.flush()
}

fn bench(times: u32, lines: &[&[u8]], vars: &[Variable], host: &Host) {
    let mut arena = Bump::new();
    let (mut compiled, mut sum) = (0_u64, 0_u64);
    host.set(0.0, 3.0, 5.0);
    for _ in 0..times {
        for line in lines {
            // a tree lives as long as its expression is worked on
            arena.reset();
            if let Ok(root) = compile(line, vars, Options::default(), &arena) {
                compiled += 1;
                for k in 0..20 {
                    host.x.set(f64::from(k));
                    sum = sum.wrapping_add(bits(eval(&root)));
                }
            }
        }
    }
    println!("compiled {compiled} sum {sum:016x}");
}

fn usage(msg: &str) -> ExitCode {
    eprintln!("te_dump: {msg}");
    ExitCode::from(2)
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args_os()
        .skip(1)
        .map(|a| a.to_string_lossy().into_owned())
        .collect();
    let (times, config, path) = match &args[..] {
        [mode, n, path] if mode == "bench" => match n.parse::<u32>() {
            Ok(n) => (Some(n), "default", path),
            Err(_) => return usage("bad count"),
        },
        [config, path] => (None, config.as_str(), path),
        _ => return usage("usage: CONFIG FILE | bench N FILE"),
    };
    let text = match std::fs::read(path) {
        Ok(text) => text,
        Err(e) => return usage(&e.to_string()),
    };
    let text = text.strip_suffix(b"\n").unwrap_or(&text);
    let lines: Vec<&[u8]> = text.split(|&c| c == b'\n').collect();

    let host = Host {
        x: Cell::new(0.0),
        y: Cell::new(0.0),
        z: Cell::new(0.0),
    };
    let base = 100.0;
    let g0 = move || base;
    let g1 = move |a| base + f1(a);
    let g2 = move |a, b| base + f2(a, b);
    let g3 = move |a, b, c| base + f3(a, b, c);
    let g4 = move |a, b, c, d| base + f4(a, b, c, d);
    let g5 = move |a, b, c, d, e| base + f5(a, b, c, d, e);
    let g6 = move |a, b, c, d, e, f| base + f6(a, b, c, d, e, f);
    let g7 = move |a, b, c, d, e, f, g| base + f7(a, b, c, d, e, f, g);

    let var = |name, v| Variable {
        name,
        to: Binding::Var(v),
    };
    let fun = |name, f, pure| Variable {
        name,
        to: Binding::Func { f, pure },
    };
    let mut vars = vec![
        var("x", &host.x),
        var("y", &host.y),
        var("z", &host.z),
        fun("f0", Func::F0(&f0), true),
        fun("f1", Func::F1(&f1), true),
        fun("f2", Func::F2(&f2), true),
        fun("f3", Func::F3(&f3), true),
        fun("f4", Func::F4(&f4), true),
        fun("f5", Func::F5(&f5), true),
        fun("f6", Func::F6(&f6), true),
        fun("f7", Func::F7(&f7), true),
    ];
    for (prefix, pure) in [
        (["g0", "g1", "g2", "g3", "g4", "g5", "g6", "g7"], false),
        (["h0", "h1", "h2", "h3", "h4", "h5", "h6", "h7"], true),
    ] {
        vars.extend([
            fun(prefix[0], Func::F0(&g0), pure),
            fun(prefix[1], Func::F1(&g1), pure),
            fun(prefix[2], Func::F2(&g2), pure),
            fun(prefix[3], Func::F3(&g3), pure),
            fun(prefix[4], Func::F4(&g4), pure),
            fun(prefix[5], Func::F5(&g5), pure),
            fun(prefix[6], Func::F6(&g6), pure),
            fun(prefix[7], Func::F7(&g7), pure),
        ]);
    }

    if let Some(times) = times {
        bench(times, &lines, &vars, &host);
        return ExitCode::SUCCESS;
    }
    let opts = Options {
        pow_from_right: config == "from_right" || config == "both",
        nat_log: config == "nat_log" || config == "both",
    };
    if config != "default" && !opts.pow_from_right && !opts.nat_log {
        return usage("unknown config");
    }
    let mut out = BufWriter::new(io::stdout().lock());
    match dump(&mut out, &lines, &vars, &host, opts) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => usage(&e.to_string()),
    }
}
