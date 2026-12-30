// wordfreq FILE: how many different words FILE has (split on spaces and
// newlines), then the 10 most common, by count then by bytes. One thread,
// the file read whole, a map from each word (a slice of the file) to its
// count.
use std::collections::HashMap;

fn count(data: &[u8]) -> HashMap<&[u8], u64> {
    let mut counts: HashMap<&[u8], u64> = HashMap::new();
    let mut p = 0;
    while p < data.len() {
        while p < data.len() && (data[p] == b' ' || data[p] == b'\n') {
            p += 1;
        }
        if p == data.len() {
            break;
        }
        let w = p;
        while p < data.len() && data[p] != b' ' && data[p] != b'\n' {
            p += 1;
        }
        *counts.entry(&data[w..p]).or_insert(0) += 1;
    }
    counts
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 2 {
        eprintln!("usage: wordfreq FILE");
        std::process::exit(2);
    }
    let data = match std::fs::read(&args[1]) {
        Ok(d) => d,
        Err(e) => {
            eprintln!("wordfreq: {}", e);
            std::process::exit(1);
        }
    };
    let counts = count(&data);
    let mut list: Vec<(&[u8], u64)> = counts.into_iter().collect();
    list.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(b.0)));
    println!("{} different words", list.len());
    for (w, n) in list.iter().take(10) {
        println!("{} {}", n, String::from_utf8_lossy(w));
    }
}
