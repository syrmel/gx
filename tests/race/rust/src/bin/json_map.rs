// json_map FILE N: json.rs with a hash map per object, as lib/json.gx has.
// bumpalo never runs drops, so std's HashMap would leak its buffer on every
// parse; hashbrown's takes the arena as its allocator (the allocator-api2
// feature of both crates), so the map's table lives in the arena too.
use bumpalo::collections::Vec as BVec;
use bumpalo::Bump;
use hashbrown::{DefaultHashBuilder, HashMap};

type Fields<'a> = HashMap<&'a str, &'a Json<'a>, DefaultHashBuilder, &'a Bump>;

const MAX_DEPTH: usize = 128;

enum Json<'a> {
    Null,
    Bool(#[allow(dead_code)] bool),
    Num(#[allow(dead_code)] f64, #[allow(dead_code)] &'a str),
    Str(&'a str),
    Arr(&'a [&'a Json<'a>]),
    Obj(&'a Fields<'a>),
}

struct Parser<'a> {
    src: &'a [u8],
    pos: usize,
    arena: &'a Bump,
}

type Res<T> = Result<T, String>;

impl<'a> Parser<'a> {
    fn err<T>(&self, msg: &str) -> Res<T> {
        Err(format!("{} at byte {}", msg, self.pos))
    }

    fn peek(&self) -> u8 {
        if self.pos < self.src.len() { self.src[self.pos] } else { 0 }
    }

    fn skip_space(&mut self) {
        while matches!(self.peek(), b' ' | b'\t' | b'\n' | b'\r') {
            self.pos += 1;
        }
    }

    fn word(&mut self, w: &str, v: &'a Json<'a>) -> Res<&'a Json<'a>> {
        if self.src[self.pos..].starts_with(w.as_bytes()) {
            self.pos += w.len();
            Ok(v)
        } else {
            self.err("bad literal")
        }
    }

    fn hex4(&mut self) -> Res<u32> {
        if self.pos + 4 > self.src.len() {
            return self.err("short \\u escape");
        }
        let s = std::str::from_utf8(&self.src[self.pos..self.pos + 4]).or_else(|_| self.err("bad \\u escape"))?;
        let v = u32::from_str_radix(s, 16).or_else(|_| self.err("bad \\u escape"))?;
        self.pos += 4;
        Ok(v)
    }

    fn string_lit(&mut self) -> Res<&'a str> {
        self.pos += 1; // the opening quote
        let start = self.pos;
        // fast path: no escapes, borrow the source
        while self.pos < self.src.len() && self.src[self.pos] != b'"' && self.src[self.pos] != b'\\' {
            self.pos += 1;
        }
        if self.peek() == b'"' {
            let s = std::str::from_utf8(&self.src[start..self.pos]).or_else(|_| self.err("bad utf-8"))?;
            self.pos += 1;
            return Ok(s);
        }
        let mut out: BVec<'a, u8> = BVec::new_in(self.arena);
        out.extend_from_slice(&self.src[start..self.pos]);
        loop {
            if self.pos >= self.src.len() {
                return self.err("unterminated string");
            }
            let c = self.src[self.pos];
            self.pos += 1;
            match c {
                b'"' => break,
                b'\\' => {
                    let e = self.peek();
                    self.pos += 1;
                    match e {
                        b'"' => out.push(b'"'),
                        b'\\' => out.push(b'\\'),
                        b'/' => out.push(b'/'),
                        b'b' => out.push(8),
                        b'f' => out.push(12),
                        b'n' => out.push(b'\n'),
                        b'r' => out.push(b'\r'),
                        b't' => out.push(b'\t'),
                        b'u' => {
                            let mut u = self.hex4()?;
                            if (0xd800..0xdc00).contains(&u) && self.src[self.pos..].starts_with(b"\\u") {
                                self.pos += 2;
                                let lo = self.hex4()?;
                                u = 0x10000 + ((u - 0xd800) << 10) + (lo.wrapping_sub(0xdc00) & 0x3ff);
                            }
                            let ch = char::from_u32(u).unwrap_or('\u{fffd}');
                            let mut buf = [0u8; 4];
                            out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
                        }
                        _ => return self.err("bad escape"),
                    }
                }
                _ => out.push(c),
            }
        }
        std::str::from_utf8(out.into_bump_slice()).or_else(|_| self.err("bad utf-8"))
    }

    fn number(&mut self) -> Res<&'a Json<'a>> {
        let start = self.pos;
        while matches!(self.peek(), b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') {
            self.pos += 1;
        }
        let text = std::str::from_utf8(&self.src[start..self.pos]).or_else(|_| self.err("bad number"))?;
        let n: f64 = text.parse().or_else(|_| self.err("bad number"))?;
        Ok(self.arena.alloc(Json::Num(n, text)))
    }

    fn value(&mut self, depth: usize) -> Res<&'a Json<'a>> {
        self.skip_space();
        let c = self.peek();
        if (c == b'{' || c == b'[') && depth >= MAX_DEPTH {
            return self.err("nested too deep");
        }
        match c {
            b'{' => {
                self.pos += 1;
                let mut fields: Fields<'a> = HashMap::new_in(self.arena);
                self.skip_space();
                if self.peek() == b'}' {
                    self.pos += 1;
                    let f = self.arena.alloc(fields);
                    return Ok(self.arena.alloc(Json::Obj(f)));
                }
                loop {
                    self.skip_space();
                    if self.peek() != b'"' {
                        return self.err("expected a key");
                    }
                    let k = self.string_lit()?;
                    self.skip_space();
                    if self.peek() != b':' {
                        return self.err("expected ':'");
                    }
                    self.pos += 1;
                    let v = self.value(depth + 1)?;
                    fields.insert(k, v);
                    self.skip_space();
                    match self.peek() {
                        b',' => self.pos += 1,
                        b'}' => {
                            self.pos += 1;
                            let f = self.arena.alloc(fields);
                    return Ok(self.arena.alloc(Json::Obj(f)));
                        }
                        _ => return self.err("expected ',' or '}'"),
                    }
                }
            }
            b'[' => {
                self.pos += 1;
                let mut items: BVec<'a, &'a Json<'a>> = BVec::new_in(self.arena);
                self.skip_space();
                if self.peek() == b']' {
                    self.pos += 1;
                    return Ok(self.arena.alloc(Json::Arr(items.into_bump_slice())));
                }
                loop {
                    items.push(self.value(depth + 1)?);
                    self.skip_space();
                    match self.peek() {
                        b',' => self.pos += 1,
                        b']' => {
                            self.pos += 1;
                            return Ok(self.arena.alloc(Json::Arr(items.into_bump_slice())));
                        }
                        _ => return self.err("expected ',' or ']'"),
                    }
                }
            }
            b'"' => {
                let s = self.string_lit()?;
                Ok(self.arena.alloc(Json::Str(s)))
            }
            b't' => self.word("true", self.arena.alloc(Json::Bool(true))),
            b'f' => self.word("false", self.arena.alloc(Json::Bool(false))),
            b'n' => self.word("null", self.arena.alloc(Json::Null)),
            b'-' | b'0'..=b'9' => self.number(),
            _ => self.err("unexpected character"),
        }
    }
}

fn parse<'a>(arena: &'a Bump, src: &'a [u8]) -> Res<&'a Json<'a>> {
    let mut p = Parser { src, pos: 0, arena };
    let v = p.value(0)?;
    p.skip_space();
    if p.pos != src.len() {
        return p.err("trailing text");
    }
    Ok(v)
}

#[derive(Default, Clone, Copy)]
struct Stats {
    nodes: usize,
    depth: usize,
    str_bytes: usize,
    key_bytes: usize,
}

fn walk(v: &Json, depth: usize, st: &mut Stats) {
    st.nodes += 1;
    st.depth = st.depth.max(depth);
    match v {
        Json::Null | Json::Bool(_) | Json::Num(..) => {}
        Json::Str(s) => st.str_bytes += s.len(),
        Json::Arr(items) => {
            for item in items.iter() {
                walk(item, depth + 1, st);
            }
        }
        Json::Obj(fields) => {
            for (k, item) in fields.iter() {
                st.key_bytes += k.len();
                walk(item, depth + 1, st);
            }
        }
    }
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 {
        eprintln!("usage: json FILE N");
        std::process::exit(2);
    }
    let src = std::fs::read(&args[1]).unwrap_or_else(|e| {
        eprintln!("json: {}", e);
        std::process::exit(1);
    });
    let n: usize = args[2].parse().unwrap_or(1);
    let mut st = Stats::default();
    let mut arena = Bump::new();
    for _ in 0..n {
        arena.reset();
        let doc = parse(&arena, &src).unwrap_or_else(|e| {
            eprintln!("json: {}", e);
            std::process::exit(1);
        });
        let mut s = Stats::default();
        walk(doc, 1, &mut s);
        st = s;
    }
    println!("nodes {} depth {} strings {} keys {}", st.nodes, st.depth, st.str_bytes, st.key_bytes);
}
