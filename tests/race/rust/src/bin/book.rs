// book [-q] < messages: the order book of tests/book (slab.gx's design): orders
// and price levels are entries of a slab named by keys, linked by keys (an
// order's place in its level's queue, a level's place in its side's treap);
// a hash map per side finds a level by price, one map finds an order by id.
// Messages are gen.gx's; the summary is ref.py's.
use slab::Slab;
use std::collections::HashMap;
use std::io::{BufRead, BufWriter, Write};

struct Order {
    id: i64,
    buy: bool,
    price: i64,
    qty: i64,
    owner: String,
    prev: Option<usize>,
    next: Option<usize>,
    level: usize,
}

struct Level {
    price: i64,
    qty: i64,
    count: i64,
    head: Option<usize>,
    tail: Option<usize>,
    left: Option<usize>,
    right: Option<usize>,
    prio: u64,
}

struct Side {
    levels: Slab<Level>,
    px: HashMap<i64, usize>,
    root: Option<usize>,
}

struct Stats {
    quiet: bool,
    trades: i64,
    volume: i64,
    hash: u64,
    selfs: i64,
    cancels: i64,
    misses: i64,
}

struct Book {
    bids: Side,
    asks: Side,
    orders: Slab<Order>,
    ids: HashMap<i64, usize>,
    rng: u64,
    st: Stats,
}

struct Msg {
    cancel: bool,
    id: i64,
    buy: bool,
    price: i64,
    qty: i64,
    owner: String,
}

fn mix(h: u64, x: i64) -> u64 {
    (h ^ x as u64).wrapping_mul(1099511628211)
}

impl Stats {
    fn trade(&mut self, out: &mut impl Write, taker: i64, maker: i64, price: i64, qty: i64, same: bool) {
        self.trades += 1;
        self.volume += qty;
        if same {
            self.selfs += 1;
        }
        self.hash = mix(mix(mix(mix(self.hash, taker), maker), price), qty);
        if !self.quiet {
            writeln!(out, "T {} {} {} {}", taker, maker, price, qty).unwrap();
        }
    }
}

fn number(b: &[u8], i: usize) -> i64 {
    let mut n = 0;
    let mut j = i;
    while j < b.len() && b[j].is_ascii_digit() {
        n = n * 10 + (b[j] - b'0') as i64;
        j += 1;
    }
    n
}

fn skip(b: &[u8], i: usize) -> usize {
    let mut j = i;
    while j < b.len() && b[j] != b' ' {
        j += 1;
    }
    j + 1
}

fn parse(line: &[u8]) -> Msg {
    let id = number(line, 2);
    if line[0] == b'X' {
        return Msg { cancel: true, id, buy: false, price: 0, qty: 0, owner: String::new() };
    }
    let mut i = skip(line, 2);
    let buy = line[i] == b'B';
    i += 2;
    let price = number(line, i);
    i = skip(line, i);
    let qty = number(line, i);
    i = skip(line, i);
    Msg { cancel: false, id, buy, price, qty, owner: String::from_utf8_lossy(&line[i..]).into_owned() }
}

fn prio(rng: &mut u64) -> u64 {
    *rng ^= *rng << 13;
    *rng ^= *rng >> 7;
    *rng ^= *rng << 17;
    *rng
}

fn lowest(t: &Side) -> Option<usize> {
    let mut n = t.root;
    loop {
        let h = n?;
        if t.levels[h].left.is_none() {
            return Some(h);
        }
        n = t.levels[h].left;
    }
}

fn highest(t: &Side) -> Option<usize> {
    let mut n = t.root;
    loop {
        let h = n?;
        if t.levels[h].right.is_none() {
            return Some(h);
        }
        n = t.levels[h].right;
    }
}

// p is in t.levels already, unlinked
fn insert(t: &mut Side, root: Option<usize>, p: usize) -> usize {
    let Some(r) = root else { return p };
    if t.levels[p].price < t.levels[r].price {
        let l = insert(t, t.levels[r].left, p);
        t.levels[r].left = Some(l);
        if t.levels[l].prio > t.levels[r].prio {
            t.levels[r].left = t.levels[l].right;
            t.levels[l].right = Some(r);
            return l;
        }
    } else {
        let g = insert(t, t.levels[r].right, p);
        t.levels[r].right = Some(g);
        if t.levels[g].prio > t.levels[r].prio {
            t.levels[r].right = t.levels[g].left;
            t.levels[g].left = Some(r);
            return g;
        }
    }
    r
}

// every price in a is below every price in b
fn merge(t: &mut Side, a: Option<usize>, b: Option<usize>) -> Option<usize> {
    let Some(x) = a else { return b };
    let Some(y) = b else { return a };
    if t.levels[x].prio > t.levels[y].prio {
        let r = merge(t, t.levels[x].right, b);
        t.levels[x].right = r;
        return Some(x);
    }
    let l = merge(t, a, t.levels[y].left);
    t.levels[y].left = l;
    Some(y)
}

fn remove(t: &mut Side, root: Option<usize>, price: i64) -> Option<usize> {
    let r = root?;
    if price < t.levels[r].price {
        let l = remove(t, t.levels[r].left, price);
        t.levels[r].left = l;
        return Some(r);
    }
    if price > t.levels[r].price {
        let g = remove(t, t.levels[r].right, price);
        t.levels[r].right = g;
        return Some(r);
    }
    merge(t, t.levels[r].left, t.levels[r].right)
}

// take order h off its level, and the level off its side t once it is empty
fn unlink(orders: &mut Slab<Order>, ids: &mut HashMap<i64, usize>, t: &mut Side, h: usize) {
    let (oid, price, qty, lh, prev, next) = {
        let o = &orders[h];
        (o.id, o.price, o.qty, o.level, o.prev, o.next)
    };
    if let Some(p) = prev {
        orders[p].next = next;
    } else {
        t.levels[lh].head = next;
    }
    if let Some(x) = next {
        orders[x].prev = prev;
    } else {
        t.levels[lh].tail = prev;
    }
    t.levels[lh].qty -= qty;
    t.levels[lh].count -= 1;
    ids.remove(&oid);
    if t.levels[lh].count == 0 {
        t.root = remove(t, t.root, price);
        t.levels.remove(lh);
        t.px.remove(&price);
    }
    orders.remove(h);
}

fn rest(b: &mut Book, m: Msg, qty: i64) {
    let t = if m.buy { &mut b.bids } else { &mut b.asks };
    let lh = match t.px.get(&m.price) {
        Some(&h) => h,
        None => {
            let h = t.levels.insert(Level {
                price: m.price,
                qty: 0,
                count: 0,
                head: None,
                tail: None,
                left: None,
                right: None,
                prio: prio(&mut b.rng),
            });
            t.px.insert(m.price, h);
            t.root = Some(insert(t, t.root, h));
            h
        }
    };
    let tail = t.levels[lh].tail;
    let oh = b.orders.insert(Order {
        id: m.id,
        buy: m.buy,
        price: m.price,
        qty,
        owner: m.owner,
        prev: tail,
        next: None,
        level: lh,
    });
    b.ids.insert(m.id, oh);
    if let Some(x) = tail {
        b.orders[x].next = Some(oh);
    } else {
        t.levels[lh].head = Some(oh);
    }
    t.levels[lh].tail = Some(oh);
    t.levels[lh].qty += qty;
    t.levels[lh].count += 1;
}

fn apply(b: &mut Book, out: &mut impl Write, m: Msg) {
    if m.cancel {
        b.st.cancels += 1;
        let Some(&h) = b.ids.get(&m.id) else {
            b.st.misses += 1;
            return;
        };
        let t = if b.orders[h].buy { &mut b.bids } else { &mut b.asks };
        unlink(&mut b.orders, &mut b.ids, t, h);
        return;
    }
    let mut qty = m.qty;
    while qty > 0 {
        let t = if m.buy { &mut b.asks } else { &mut b.bids };
        let Some(bh) = (if m.buy { lowest(t) } else { highest(t) }) else { break };
        let best = t.levels[bh].price;
        if m.buy && best > m.price || !m.buy && best < m.price {
            break;
        }
        let Some(maker) = t.levels[bh].head else { break };
        let (oid, oqty, same) = {
            let o = &b.orders[maker];
            (o.id, o.qty, o.owner == m.owner)
        };
        let n = qty.min(oqty);
        b.st.trade(out, m.id, oid, best, n, same);
        qty -= n;
        if n == oqty {
            unlink(&mut b.orders, &mut b.ids, t, maker);
        } else {
            b.orders[maker].qty -= n;
            t.levels[bh].qty -= n;
        }
    }
    if qty > 0 {
        rest(b, m, qty);
    }
}

// the best 3 levels of a side: in order, or highest first (desc)
fn tops(t: &Side, root: Option<usize>, desc: bool, out: &mut Vec<(i64, i64, i64)>) {
    let Some(h) = root else { return };
    let l = &t.levels[h];
    tops(t, if desc { l.right } else { l.left }, desc, out);
    if out.len() < 3 {
        out.push((l.price, l.qty, l.count));
    }
    if out.len() < 3 {
        tops(t, if desc { l.left } else { l.right }, desc, out);
    }
}

fn new_side() -> Side {
    Side { levels: Slab::new(), px: HashMap::new(), root: None }
}

fn main() {
    let quiet = std::env::args().nth(1).as_deref() == Some("-q");
    let mut b = Book {
        bids: new_side(),
        asks: new_side(),
        orders: Slab::new(),
        ids: HashMap::new(),
        rng: 2463534242,
        st: Stats { quiet, trades: 0, volume: 0, hash: 14695981039346656037, selfs: 0, cancels: 0, misses: 0 },
    };
    let stdin = std::io::stdin();
    let mut input = stdin.lock();
    let mut out = BufWriter::new(std::io::stdout().lock());
    let mut line = Vec::new();
    loop {
        line.clear();
        if input.read_until(b'\n', &mut line).unwrap() == 0 {
            break;
        }
        if line.last() == Some(&b'\n') {
            line.pop();
        }
        apply(&mut b, &mut out, parse(&line));
    }
    let mut bids = Vec::new();
    let mut asks = Vec::new();
    tops(&b.bids, b.bids.root, true, &mut bids);
    tops(&b.asks, b.asks.root, false, &mut asks);
    let s = &b.st;
    writeln!(out, "trades {} volume {} hash {}", s.trades, s.volume, s.hash).unwrap();
    writeln!(out, "self_trades {}", s.selfs).unwrap();
    writeln!(out, "cancels {} misses {}", s.cancels, s.misses).unwrap();
    writeln!(out, "orders {} bid_levels {} ask_levels {}", b.orders.len(), b.bids.levels.len(), b.asks.levels.len()).unwrap();
    for (p, q, c) in bids {
        writeln!(out, "bid {} {} {}", p, q, c).unwrap();
    }
    for (p, q, c) in asks {
        writeln!(out, "ask {} {} {}", p, q, c).unwrap();
    }
}
