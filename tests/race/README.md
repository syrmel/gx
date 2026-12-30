# race: G against Rust with arenas (a pilot of rows 4 and 5 of the first kill-criteria draft)

A **pilot**, not counted against the kill criteria. Its job is to test the
method (the counting rule, the harness) and give a first idea of the
ratios, before the criteria are frozen. The counted run needs programs the author
did not write and a Rust programmer who did not write the Rust.

## Validity limits

- One model wrote both sides in one session. Nobody has reviewed the Rust.
- trees and wordfreq were written to be fast, not as the request-shaped
  programs the project is aimed at. json is closer to them.
- Times are from one shared machine; read ratios, not absolute numbers.

## The counting rule (written before any Rust, symmetric since 2026-11-24)

Row 4 counts what a programmer writes only to keep memory safe, per
program, as lines of code (blank and comment lines excluded, string
literals blanked) and per KLOC. Both sides count the same functions: where
a G module has more than the Rust program does (`lib/json.gx` also has
`render`, `encode` and accessors), `count.sh` counts only the range that
matches (`FILE#BEGIN#END`).

G (the rule of `tests/marks_metrics.sh`):
- parameter marks: the words `mut`, `into`, `keep` in a `fn` signature, up
  to the first `{` (a signature spread over lines is undercounted);
- `lift(` calls.

Rust:
- lifetime tokens: `'a`, `'b`, ... anywhere, not `'static`, not `'_`, not
  loop labels (`'outer: loop`);
- `&mut` in a `fn` signature (a parameter or a receiver: `&mut x`,
  `&'a mut x`, `&mut self`, `&mut impl Trait`), read across lines. It is
  the counterpart of G's `mut` on a parameter; `let mut` and G's local
  `mut` are counted on neither side;
- arena handles: `Bump`, `Arena<` in a `fn` signature (a parameter or a
  return type);
- shared-ownership wrappers: `Rc<`, `RefCell<`, `Cell<`;
- their counterparts between threads (added 2026-11-25, for the corpus's one
  service): `Arc<`, `Mutex<`, `RwLock<`, and an atomic as the type of a field
  or parameter. No earlier program has one, so no earlier count moved. A row
  that has some is reported under both rules;
- `unsafe` blocks, reported in a column of their own, not counted.

Not counted on either side: `&T` and `&mut T` in types of fields and
locals, `&` on shared references (G's `&T` and Rust's `&T` are the ordinary
reference syntax).

Rust elides lifetimes wherever it can, so a program with no lifetime
written scores 0 for them whatever its shape; read counts with the shape
of the data (does a type hold references into the arena?).

Verdict per program (the kill-criteria draft's row 4): G at most half of
Rust's count is a win; equal counts (both 0 is the usual case) are a tie,
listed apart and left out of the share of wins; fewer but not half, and
more, are listed as they are. The criterion's 70% is over the programs
without a tie.

## Programs

| name | G | Rust | C, Go |
|---|---|---|---|
| trees | tests/compare/trees.gx | rust/src/bin/trees.rs | tests/compare/trees.{c,go} |
| wordfreq | tests/compare/wordfreq.gx | rust/src/bin/wordfreq.rs | tests/compare/wordfreq.{c,go} |
| json | tests/race/json.gx (over lib/json.gx) | rust/src/bin/json.rs (objects as pair slices; timed only, not in row 4's table) | none |
| json_map | the same | rust/src/bin/json_map.rs (a hash map per object, as lib/json.gx has, via hashbrown in the arena) | none |
| nbody, fannkuch, spectral, 1brc, chat | tests/compare/*.gx, examples/g1brct.gx, examples/gchat.gx | rust/src/bin/ of the same names (added 2026-11-27; not in row 4's table) | tests/compare/*.{c,go}, tests/chat/server.go |
| book | tests/book/slab.gx + msg.gx (slab[T], handles) | rust/src/bin/book.rs (the `slab` crate, keys) | tests/compare/book.c, tests/book/book.go |

## Run

    sh tests/race/count.sh          # row 4: the annotation table (corpus too)
    make compare ONLY="trees wordfreq json json_map book"   # row 5 (RUNS=3)

## The rest of `make compare` in Rust (criterion I4)

Predictions, 2026-11-27, written before any of this Rust. From the night of
the 27th, G over C is: nbody 1.09, fannkuch 0.84, spectral 1.02, 1brc 1.01
(one thread) and 1.38 (32), chat's p99 3.23 (one thread) and 1.25 (eight).

How they are written: the plain counterpart of the Go and C programs, `std`
and the crates already used here (1brc's map is `hashbrown`, as `wordfreq`
would use for speed; `mmap` and chat's epoll are declared by hand, no crate).
chat follows the C server (threads with an epoll and a listener each, rooms
shared behind mutexes, connections in `Arc`), not a thread per connection,
which would be the weaker program to be measured against.

| Program | G / Rust time, predicted | G / Rust memory, predicted |
|---|---|---|
| nbody | 0.95 to 1.20 | 0.7 to 1.2 |
| fannkuch | 0.75 to 1.10 | 0.6 to 1.1 |
| spectral | 0.90 to 1.15 | 0.8 to 1.2 |
| 1brc, 32 threads | 1.10 to 1.50 | 0.9 to 1.1 |
| chat p99, 8 threads | 1.0 to 1.5 | 1.5 to 2.5 |

With these five the benchmarks' median time against Rust stays within 1.25x
and json stays the one over 1.5x; the memory median comes under 1.25x, as the
three small programs pull it down, while json, the order book and chat stay
over 1.5x.

Measured 2026-11-27 (g ff556da and these ports; `make compare ONLY="nbody
fannkuch spectral 1brc chat" RUNS=5`, 32 cores, otherwise idle):

| Program | G / Rust time | predicted | G / Rust memory | predicted |
|---|---|---|---|---|
| nbody | 1.33 (752 ms / 566) | wrong | 1.14 | held |
| fannkuch | 0.89 (1.73 s / 1.95) | held | 1.0 | held |
| spectral | 1.27 (971 ms / 762) | wrong | 1.29 | wrong |
| 1brc, 32 threads | 1.42 (27 ms / 19) | held | 1.00 | held |
| chat p99, 8 threads | 1.35 (8.9 ms / 6.6) | held | 2.0 (88 MB / 44) | held |

On one thread: 1brc 1.16, chat's p99 3.43 (G 5.1 s with 5% of the lines not
delivered, Rust 1.49 s, C 1.42).

With these, and the night's trees (0.75), wordfreq (0.91), order book (1.33)
and json by maps (2.60), the benchmarks' median time against Rust is 1.33x:
over the limit, **against the prediction**. The memory median is 1.16x (held),
with json, the order book and chat over 1.5x (held).

Where G is behind on nbody and spectral, so is C (Rust over C 0.82 and 0.80,
G over C 1.09 and 1.01): C and G are built by gcc, Rust by LLVM, and no cause
has been looked for.
