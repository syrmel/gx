# paste (toybox toys/posix/paste.c, 130 lines of C, 220 of G)

Ported naively, in the original's structure: one `paste_files` with the same
loop, the same `any`/`dcount`/`dpos` bookkeeping and the same delimiter rules
(`\0`, escapes through toybox's `unescape` table, an unknown escape writes the
backslash and goes on, UTF-8 delimiters with zero-width marks, a delimiter list
that cycles); the open files as a list of `Src` (reader index, open flag) over
a list of readers, all `-` sharing one reader as the original's FILEs share
`stdin`.
Oracle: `ref/paste_ref.c` (the original's statements on stdio),
`sh tests/corpus/paste.sh`: 414 runs (23 delimiter lists x 18 inputs: uneven
files, an empty file, blank lines, a last line without newline, UTF-8,
embedded NULs, `-` once and twice, a missing file first and last, with and
without `-s`), stdout, stderr and status equal. A mutant (`dcount` always 1)
is caught. A bare `-d` (a missing argument) is left out of the matrix: the
message is the option parser's, not the original's.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | `args := flag.parse(specs, args())` | E1008 (a builtin cannot be redeclared), then E1236 twice | the local is `parsed` | other (a name: the habit of calling it `args`) |

No error for memory safety, no mark needed beyond `mut p &Paste`; the files'
readers kept in a list of structs and read through `p.rs[p.srcs[si].rid].line()`
were accepted at the first try. The `wcwidth` prototype that fold needed was
written in advance here (the same C block of two functions, no `iswspace`).

## Found by `make compare` (2026-11-25)

The port had no `pool` around a line, so every line stayed in the arena: 548 MB
for two files of 3M lines, against 2 MB in C and Rust, at 1.4x Rust's time. A
`pool` around the body of the per-source loop (2 lines and the indentation) was
accepted at once: 2.3 MB, Rust's time. Neither the oracle nor `gxc vet` said
anything: the loop's growth is through a method of a value in a list. Kind: port
bug; also a data point for the `grows` lint.

## Counts (`tests/race/count.sh`'s rule)

220 lines, 1 mark (`mut p &Paste` on `paste_files`), 0 `lift`, 0 restructured
lines. Library gaps: as fold's, no `wcwidth` and no locale in lib, the
UTF-8 decoder written again (the same 30 lines in both programs: a shared
`lib/utf8` is the obvious fix).

## Rust (2026-11-25, provisional: no human review)

`rust/src/bin/paste.rs` and `utf8.rs`. Reviewed by an agent that did not write it (not the Rust programmer the protocol asks for) and clippy-pedantic clean. 5 annotations (3 on the
writer) against G's 1. `make compare`: C 333 ms, G 270, Rust 258; 1.9, 2.3
and 1.9 MB.

From the review: the decoder bug of `LOG-fold.md` also changed what `-d` with
invalid UTF-8 writes, in both ports (fixed, in the oracle's runs).
