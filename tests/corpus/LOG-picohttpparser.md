# picohttpparser (h2o/picohttpparser picohttpparser.c, 715 lines of C, 610 of G without comments)

An HTTP request, response and header parser that returns slices of the
caller's buffer into a caller's array, and a chunked-body decoder that
rewrites its buffer in place. Ported naively, the same functions in the same
order (`picohttpparser/pico.gx`), the C's out-parameters (`int *ret`, the
token pointers) kept as `mut` parameters. The C's SSE4.2 path is not ported:
without `-msse4.2` it isn't compiled either.

## Predictions (2026-11-25, written before any code of either port)

| Predicted | Found |
|---|---|
| G marks: 10 to 15, `keep` on the buffer parameters; 0 `lift` | **wrong**: 64 marks, of them 9 `keep` (as foreseen) and 55 `mut`; 0 `lift` |
| Rust: 25 to 40 annotations; row 4 a win for G | **wrong**: Rust 52, G 64: **a loss** |
| the out-parameters may have to become a struct | not forced: the checker accepted the C's form |
| row 5: G within 1.3x of the C; Rust about equal to it | G **wrong** (1.5x); Rust right (1.1x) |
| risk: a false refusal around slices stored into the caller's array, or the decoder writing the buffer under them | none in the module; the slice type of the first naive choice was refused (below) |

## Oracle

`sh tests/corpus/picohttpparser.sh`: a differential test, because the
original's `test.c` is a C program on a C API. Every literal its tests pass to
a parser or the decoder (94 calls) and generated requests, responses, header
blocks and chunked bodies (valid, mutated, truncated at every length,
`last_len` at splits, the decoder fed in pieces, the 100 KB overhead limit)
through the original (`ref/pico_dump.c`) and both ports: every return value,
output, header and decoder state equal, 414,610 results (lines of output,
over both ports and three seeds).
Strings are compared as length and hash, not as offsets (G has no way to ask
where a slice lies). The inputs of five seeds reach 100% of the original's branches and
every line but a `default:` holding an `assert` that can't fire (gcov).
Six mutants of the port (the printable range, `is_complete`'s
back-up, the hex digit limit, continuation lines, the overhead limit, trailing
tabs) were each caught. `last_len` past the end is not generated: the original
reads out of bounds there. The script also checks that headers kept past the
pool of their buffer are refused (E2013).

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | `pub` on struct fields | E0084 | removed | other (my syntax) |
| 2 | the buffer as `[]u8`: its slices can't be stored in the headers and out-parameters (a read-only `[]u8` has no spelling in a field's type) | E1321, E1087, E1203 (9 errors) | the buffer is a `string` in the three parsers; the decoder keeps `[]u8` | **representation** (language limit) |
| 3 | `*method or { }` read as `*(method or { })` | E1200 x2 | `(*method) or { }` | other |
| 4 | the functions that store slices of the buffer | E2026 x3, then the rest by `gx fix` (4 rounds) | `keep buf` on 9 functions | marks |
| 5 | driver: a record's fields looped over by value, passed to a function that changes them | E1015 x2 | `for mut r` | driver |
| 6 | driver: a `pool` round one line's `split`, a part of it kept | E2005 | sliced from the text instead: `f[0]` is a view of text outside the pool, but counts as the pool's | driver, **false refusal** (conservative) |
| 7 | driver: a view of a list kept in a struct | E2001 | `.take()` | driver |

**Refusal 2 is the finding.** The C takes `const char *` and only reads it.
In G a function that returns slices of a `[]u8` it only reads cannot say so in
the result's type. The two ways out: make the input a `string` (done; a
server that reads into a `[]u8` must then copy it, or build the string
through C), or declare the buffer `mut` all the way up although nothing writes
it. The second also compiled: 73 marks (9 `keep`, 8 `into`, 56 `mut`) against
64, and every caller needs a writable buffer.

With the buffer a `string`, the decoder's in-place rewrite can't touch the
parsers' views: it takes a `[]u8`, and getting one from a `string` is a copy.
The question the port was meant to ask (a buffer rewritten under live views)
does not arise, because the two halves can't share a buffer.

## Library and language gaps

- No copy between slices, or from a `string` into a `[]u8`: `memmove` through a
  `fn C.` in both the module and the driver. The driver also needs each chunk
  record's bytes as a writable `[]u8`, a second copy of them.
- No `goto` or labelled `break`: the decoder's state machine is a function of
  its own (`run`) so that its two exits are returns.

## Counts (`tests/race/count.sh`'s rule)

| | lines | annotations | of them |
|---|---:|---:|---|
| G | 610 | 64 (10.5% of lines) | 9 `keep`; 55 `mut`, 13 of them the C's `int *ret` |
| Rust | 457 | 52 (11.4%) | 28 lifetimes, 24 `&mut` |

0 `lift`, 0 lines restructured for the checker. Against the draft kill
criteria: row 1 (forced changes per line, red over 8%) is **red** for this
program, row 4 is a loss.

**Read the loss with the port styles.** The G port kept the C's shape (a
position and an error code written through pointers); the Rust port, held to
"idiomatic", returns `Result` from a cursor, which removes the `ret` and `pos`
parameters. Of the lifetime-like annotations alone G has 9 and Rust 28. A G
port restructured the same way was not written, so what it would count is not
known; the figure that counts under the protocol is 64 against 52.

## Rust (2026-11-25, provisional: not reviewed)

`rust/src/pico.rs`, std only, nothing allocated: `Header<'a>` borrows the
input, a `Cursor` replaces the C's pointer pair, `Result` its `ret`. Clippy
pedantic passes; the oracle's runs are equal.

## Speed and memory (`make compare ONLY=pico PICON=300`, best of 7)

| C | G | Rust | G/C | G/Rust | C mem | G mem | Rust mem |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 607 ms | 914 ms | 669 ms | 1.51x | 1.37x | 10 MB | 16 MB | 10 MB |

Row 5 is crossed on both (over 25% slower and over 50% bigger than Rust).

Where G's time goes, by editing the generated C one cause at a time:

- Without the bounds check of a string index and the overflow checks of `+`
  and `-`: 704 ms against 929 (1.16x the C's 607). Not separated further.
- The first G driver copied a chunk byte by byte where the C calls `memmove`:
  1133 ms against 929. The driver's fault, fixed before the table above.

Memory: G reports 16.8 MB in arenas and owners (`GX_STATS=1`). The likely
extra over C and Rust is the driver's second copy of the chunk records and the
outgrown arrays of its record list; **not measured**.

**A harness fault found on the way:** the C driver first read each record's
line with `sscanf` on the whole text, which measures its argument every time:
96% of the instructions, and C 2.4x slower than G. Every timing above is after
the fix. The other six C drivers do not have it (checked 2026-11-25): none
calls `scanf`, and under callgrind four times the input costs 3.5 to 4.0
times the instructions for nl, fold, paste, inih and tinyexpr. jsmn costs 8.7
times, with 97.5% of it in `jsmn_parse` itself, which is quadratic without
parent links (as `tests/compare.sh` says); the ports do the same work.
