// From the Benchmarks Game. Copyright © 2004-2008 Brent Fulgham,
// 2005-2024 Isaac Gouy. Revised BSD licence: see THIRD-PARTY.
// spectral N: the spectral-norm benchmark, one thread.
fn a(i: usize, j: usize) -> f64 {
    1.0 / ((i + j) * (i + j + 1) / 2 + i + 1) as f64
}

fn times(v: &[f64], out: &mut [f64], transpose: bool) {
    for (i, o) in out.iter_mut().enumerate() {
        let mut s = 0.0;
        for (j, x) in v.iter().enumerate() {
            s += if transpose { a(j, i) * x } else { a(i, j) * x };
        }
        *o = s;
    }
}

fn times_ata(v: &[f64], out: &mut [f64], tmp: &mut [f64]) {
    times(v, tmp, false);
    times(tmp, out, true);
}

fn main() {
    let n: usize = std::env::args().nth(1).and_then(|s| s.parse().ok()).unwrap_or(100);
    let mut u = vec![1.0; n];
    let mut v = vec![0.0; n];
    let mut tmp = vec![0.0; n];
    for _ in 0..10 {
        times_ata(&u, &mut v, &mut tmp);
        times_ata(&v, &mut u, &mut tmp);
    }
    let (mut vbv, mut vv) = (0.0, 0.0);
    for (x, y) in u.iter().zip(&v) {
        vbv += x * y;
        vv += y * y;
    }
    println!("{:.9}", (vbv / vv).sqrt());
}
