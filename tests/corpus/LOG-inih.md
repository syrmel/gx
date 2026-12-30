# inih (benhoyt/inih ini.c, 334 lines of C, 205 of G without comments)

Ported naively, in the original's structure: `parse_stream` with the same
loop, the same checks in the same order (BOM, start-of-line comment,
continuation, `[section]`, `name=value`, no value) and the same configuration,
the macros as the fields of a `Config`; `Src.gets` is fgets; the handler an
interface. The original edits its line buffer in place (`*end = '\0'`); the port
works on indexes into the line and slices of it.
Not ported: the custom allocator hooks (`baseline_alloc`) and the FILE read error
(`baseline_file_error`), which have no counterpart; the buffer strategy
(`INI_USE_STACK`, `INI_ALLOW_REALLOC`) only decides the longest line accepted.

Oracles, `sh tests/corpus/inih.sh` (the originals fetched by `fetch.sh`):
1. inih's own tests: `inih/unittest.gx` is a port of its `unittest.c` and
   `unittest_string.c`; for each of the 14 configurations of its
   `unittest.sh` the output equals the repository's `baseline_*.txt`;
2. a differential test: 200 generated INI texts (`ref/inigen.py`: names and
   lines at 20, 50 and 200 bytes, BOMs, CRLF, continuations, both comment
   kinds with and without a space, no value, bad sections, NULs) through the
   original built with each configuration's flags (`ref/ini_dump.c`) and
   through the port: 12 configurations x 200 = 2400 runs, output and error
   number equal. Mutants (names not truncated; the continuation test without
   its `start > 0`) are caught, one by the baselines and one by the
   differential test.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | `pub` on struct fields | E0084 | fields are public with the struct | other (syntax) |
| 2 | `fn parse_string(..., d &Dumper)` passing `d` to a writer | E1270 x2, E1110 | `mut d &Dumper` | mark |
| 3 | a local named `error` | E1008, E1236 x9 | renamed `bad` | other (a builtin's name, as `args`, `bind`, `print` are) |
| 4 | `parse_stream(cfg, src, h)` with `src` a `Src` | E1087 | `source()` returns `&Src` | other |
| 5 | the handler keeps the section for the next call (`d.prev = section`) | E2026 (handle stores data of 'section': what it is given lives for the call unless `keep`) | not taken: `keep` on the handler would push the same demand on every caller. Tried a copy | mark offered, restructuring chosen |
| 6 | after a pool per line (my choice, see below): the section and the previous name stored from it; the handler's `lift(section)` into itself | E2005 x3 (outlives this pool: store `lift(...)`), E2025 (handle stores data it makes through `d`: `into`) | `lift` in the parser, `into` on the handler | lift, mark (tried) |
| 7 | with those: the interface call from inside the pool, and the handler's last `d.prev = section` | E2011 x4 (a call through an interface that stores through what it is bound to, from outside the pool: "keep such state in a cell or map"), E2026 | the state in `cell[string]`s: `section` and `prev_name` in the parser, `prev` in the dumper (a cell copies what it is given into its own storage, so a value made in a pool can be stored in it) | restructuring |

Everything then compiled; no later error. The oracle found one bug of mine, in
the test driver's dumper (a new-section call prints the section whether or
not it changed), not in the port.

The pool per line is not forced by gxc: the parse is in a function, so without
it gxc says nothing and the parse allocates every line in the caller's arena
for as long as the caller lives (a file of a million lines holds them all). The
original reuses one buffer and allocates nothing. With the pool the memory is
bounded and refusals 6 and 7 follow; without it the port has refusals 1 to 5
only. That is the choice a G programmer writing a parser for a daemon makes, so
the log counts both.

## Counts (`tests/race/count.sh`'s rule)

`ini.gx`: 205 lines, 3 marks (`mut` on `gets` and on `parse_stream`'s source,
the handler's `(mut)`), 0 `lift` (the two that refusal 6 asked for are gone:
cells), 11 restructured lines (two `cell` declarations, nine lines that read or write
them) in `parse_stream`, one of nine functions. The pool per line is two more
lines (and the indentation of the body).

## Rust (2026-11-25, provisional: no human review)

`rust/src/inih.rs`: lines and values are slices of the text (`Cow` where long
lines are joined), section and previous name are two reused `Vec<u8>`, the
handler is a trait. It compiled with no design change: the state that took
cells in G is owned buffers the handler borrows for the call. Reviewed by an agent that did not write it (not the Rust programmer the protocol asks for) and clippy-pedantic clean. 9
annotations (5 lifetimes, 4 `&mut`) against G's 3. `make compare`: C 362 ms, G
287, Rust 192; 5.6 to 5.9 MB.

## Profile (2026-11-25)

`bench 20` over 200k lines, pinned, best of 7, edits made to the generated C
(same output); the times held across loop alignments (G 289 to 298 ms).

| G build | ms |
|---|---:|
| as is | 289 |
| no bounds checks | 276 |
| no overflow checks | 263 |
| neither | 254 |
| cells read without a copy | 244 |
| all three | 224 |
| Rust (overflow checks off, as released; on: 184) | 188 |
| C (the original) | 407 |

- **The cells the checker asked for cost time too.** A cell is a map with one
  entry underneath, and reading and writing the three of them is about 31% of
  the instructions (15% reads, 16% writes).
- **Every read copies**: `section[]`, and even `prev_name[] != ""`. The copy
  is what keeps a value valid if the cell is written while it is used; here
  nothing can be.

**Built since** (2026-11-25): a cell reads and writes its one
slot without hashing. 291 to 278 ms in the pinned run (4.5%, less than the 6%
the edit of the generated C had suggested for reads alone), 10% fewer
instructions; `make compare`: 287 to 273 ms, 1.42x Rust.

