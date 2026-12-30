# lru (golang/groupcache lru/lru.go, 133 lines of Go, 107 of G without comments)

The second set's first program: a cache that keeps entries across requests and
removes them one at a time. Ported naively in the original's order
(`lru/lru.gx`): `Cache`, `new`, `add`, `get`, `remove`, `remove_oldest`,
`remove_element`, `len`, `clear`. Go's `container/list` is a list over a
`slab[Entry]` with `?id` links (the part the cache uses: `push_front`,
`unlink`, `move_to_front`); the map holds handles. Keys and values are strings:
G's map keys can't be structs and it has no value of any type, so the
original test's struct-key cases are dropped.

## Predictions (2026-11-27, written before any G or Rust code)

| # | Predicted |
|---|---|
| L1 | The naive port keeps the list as `slab[Entry]` with `?id` links and a `map[string]id`; no `&Entry` graph is tried first, because removal would not free it |
| L2 | G: 2 to 10 parameter marks, 0 `lift` |
| L3 | At most 5 lines restructured only for the checker |
| L4 | No false refusal |
| L5 | Memory stays flat over 10 million operations on a cache of fixed size, with values of mixed lengths |
| L6 | Peak memory below Go's; time at or below Go's |
| L7 | Rust (a `Vec` of entries with index links): 1 to 5 annotations, so G has as many or more |
| L8 | Time within 1.25x of Rust; memory over 1.25x (a slab and a map each holding the key) |

And for both programs of the second set:

| # | Predicted |
|---|---|
| B1 | At least one compiler bug or false refusal not already listed in CORE.md section 7 |
| B2 | After both ports, `make core-cover` finds slices and views, errors or struct values the largest blocker, not slabs |

## Oracle

`sh tests/corpus/lru.sh`: the original built by `go` from the fetched source
with a driver (`ref/lru_dump.go`), and both ports (`lru/dump.gx`,
`rust/src/bin/lru_dump.rs`), each through the string cases of the original's
tests and 600 generated scripts (`ref/lrugen.py`: limits -1 to 20, empty,
non-ASCII and 5 kB keys and values, the callback set, unset and replaced with
the cache), and two runs of the benchmark: results, lengths and evictions equal,
in order; `clear`'s evictions sorted, since the original reports them in map
order. The original's tests pass. 1206 runs. Five mutants of the G port (a
`get` or an overwrite that doesn't move to the front, evicting at the limit, a
silent `clear`, the back not updated) were each caught. The G port is also clean
on the 601 scripts under `gxc -P`, AddressSanitizer, UBSan and
`GX_POOL_DEBUG=1` (by hand, 2026-11-28).

Not compared: a callback that calls back into the cache.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | driver: `bind(note, log)`, `note` writes `log`, into `?fn(string, string)` | E1321 | the field's type is `?fn (mut)(string, string)` | mark (in a type), correct |
| 2 | driver: `os_args()` | E1105 | `args()` | other |
| 3 | `add`: `c.ll[h].value = value` | E1272 | copy the entry out, change it, store it back (2 lines) | restructuring, a language rule. **The message says "the map owns" of a slab** (fixed in 0.40.3) |
| 4 | driver: the callback pushes the line it made onto a list in `log` | E2025 | the held lines are a map's keys, which it copies (3 lines) | restructuring, correct |
| 5 | `add`: `mut e := c.ll[h]`, `e.value = value`, `c.ll[h] = e` | E2026 | the entry stored as a literal (below) | restructuring, **false refusal** |
| 6 | `clear`: `c.ll = slab[Entry]()` and a new map | E2025 | remove the entries one at a time (below) | restructuring, correct |
| 7 | the first try at 6: `c.ll.remove(h)` in `for h, e in c.ll` | E2009 | walk the list from the front | correct |
| 8 | driver, benchmark: no `repeat` on a string | E1145 | a list and `join` | library gap |

**Refusal 5, a false one.** Assigning a parameter to a *field* of a local struct
counts as keeping it, though the local never leaves the function:

    fn f(v string) int {
        mut e := E{v: ""}
        e.v = v                  // E2026: f keeps 'v' past the call
        return e.v.len
    }

`s = v` into a plain local is accepted, and so is the literal `E{v: v}`; the
same assignment through a second name (`s := v`, `e.v = s`) is refused, and so
is a pointer. CORE.md section 7, item 7, says gxc accepts "a store into an
existing local", which holds for a plain local and not for a field. Refusal 3's
own advice leads straight into it. `gx fix` writes `keep value string` on `add`:
one mark, and a caller giving a value made in its pool was still accepted (the
cache's type can hold no reference to it). Not taken: `add` keeps nothing.

**Refusal 6.** `gx fix` writes `into c` on `clear`, which compiles. Then
`clear` can't be called inside a pool on a cache from outside it (E2011, tried),
and each call allocates a new slab and map that live as long as the cache's
arena. The loop allocates nothing.

## Counts (`tests/race/count.sh`'s rule)

G 107 lines, 9 marks (`mut c` and the like), 0 `lift`; Rust 130 lines, 9
annotations (all `&mut`): a tie. Restructured for refusals: 9 lines of 107
(2 in `add`, 7 in `clear`). With the two fixes `gx fix` offers instead of 5 and
6 it would be 2 lines and 11 marks.

## Rust (2026-11-28, provisional: nobody has reviewed it)

`rust/src/lru.rs`: a `Vec` of entries linked by `Option<usize>`, a free list, a
`HashMap<String, usize>` with std's hasher; the key is stored twice, as in G
(an `Rc<str>` would share it and add annotations). Clippy pedantic clean.

## Time and memory

`make compare ONLY=lru`, 10 million operations on 10,000 entries over 20,000
keys, values up to 256 bytes and one in 64 up to 8 kB, best of 5, 32 cores:

| | G | Go | Rust |
|---|---:|---:|---:|
| time | 1.27 s | 1.79 s | 858 ms |
| peak memory | 8.3 MB | 14 MB | 8.0 MB |

G's memory stays flat: 5.7, 5.8 and 5.9 MB in arenas and owners at 1, 10 and 40
million operations (peak RSS 9.2 to 9.4 MB).

## Profile (2026-11-28)

Where the 1.48x goes, by removing one cost at a time from scratch copies (10
million operations, median of 9, one core, G and Rust taking turns). Each step
keeps the ones above it, so a share depends a little on the order.

| Removed | G | Rust | Gap |
|---|---:|---:|---:|
| nothing | 1295 ms | 874 ms | 421 ms |
| the key's formatting (keys made before the loop) | 996 | 768 | 228 |
| the eviction callback | 934 | 764 | 170 |
| G's copy of the value on a hit (`get` returns the length) | 826 | 762 | 64 |
| G's pool per operation (one per 64) | 798 | 764 | 34 |

- **Formatting, 193 ms of the gap.** `"k${n}"` calls `snprintf`, allocates the
  digits, then allocates the join and copies them again; Rust formats into one
  reused `String`. `snprintf` and what it calls are about 29% of G's
  instructions (callgrind). With the body of the generated `gxr_fmt_u64`
  replaced by a digit loop in a scratch copy, G took 1052 ms against 1327 (runs
  of their own), the two allocations still there. gxc now does this for signed
  and unsigned integers (below).
- **Copies, 164 ms.** A hit copies the value out of the slab into the current
  arena (106 ms) where Rust returns a reference and Go shares the string;
  `remove_element` copies the key and value for a callback that ignores them
  (58 ms). Both follow from entries owning their strings (SPEC 9.4).
- **The pool per operation, 30 ms.** It is what keeps memory flat.
- **Not it:** hashing (Rust's SipHash is about 18% of its instructions, G's
  hash 8% of G's, so a like hash would widen the gap), page faults (G takes
  more, about 10 ms of system time).
- Left, 34 ms (1.04x): not split further.

Hardware counters aren't available here and `perf record` crashes, so there are
no cache-miss times; callgrind counts 1.37 times Rust's instructions.

**With the digit loop in gxc** (`make compare ONLY=lru`, old and new compiler,
best of 5): G 1.29 s before, 1.11 s after; Rust 878 and 868 ms. G/Rust goes
from 1.47x to 1.28x, still over L8's 1.25x. The table above and the predictions
below are the port as first measured. Of the other benchmarks, `nl -ba -nrz`
(a number on each of 3M lines) went from 267 to 193 ms; no other moved by more
than reruns do.

## Predictions against what was found

| # | Predicted | Found |
|---|---|---|
| L1 | slab list and map, no `&Entry` graph | held (chosen so from the start) |
| L2 | 2 to 10 marks, 0 `lift` | held: 9, 0 |
| L3 | at most 5 lines restructured | **wrong**: 9 |
| L4 | no false refusal | **wrong**: 1 (refusal 5) |
| L5 | memory flat | held |
| L6 | below Go's memory, at or below its time | held: 0.59x memory, 0.71x time |
| L7 | Rust 1 to 5 annotations, G as many or more | **wrong** on the count (9); G has as many |
| L8 | within 1.25x of Rust's time, over 1.25x its memory | **wrong** both ways: 1.48x time, 1.04x memory |
| B1 | a compiler bug or false refusal not in CORE.md section 7 | held: refusal 5 and refusal 3's message |
| B2 | slices, errors or struct values the largest blocker | open until microtar; for lru alone it is slabs (11 of 18 functions, 1 alone) |
