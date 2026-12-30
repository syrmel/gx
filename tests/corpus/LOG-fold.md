# fold (toybox toys/posix/fold.c, 97 lines of C, 194 of G)

Ported naively, in the original's structure: `do_fold` per line with the
original's variables (`ss`, `ii`, `width`, `space`, `bb`, `ww`) as offsets into
the line instead of pointers; no copy of the line is changed (the original puts
a newline over the break character and puts the character back, which is the
same as writing the part before it and a newline).
Oracle: `ref/fold_ref.c` (the original's statements on stdio, `mbrtowc` for
`utf8towc`, every FILE once), `sh tests/corpus/fold.sh`: 264 runs (22 option
sets x 12 inputs: long ASCII lines, tabs, `\r`, backspaces, accented and wide
and combining UTF-8, a NUL in a line, a last line without newline, runs of
spaces for `-s`, an empty file, `-`, a missing file, bad `-w` values), stdout,
stderr and status equal. A mutant (`>` to `>=` in the wrap test) is caught.

The original's `fold_main` calls `loopfiles` and then `loopfiles_rw` with the
same list; read literally that runs every FILE twice (stdin once, the second
read finding it at its end). I could not confirm it by running toybox (building
a downloaded tarball was refused in this environment); the port runs each FILE
once, as the usage line says, and so does the oracle. If the original does
print twice, that is a bug in it, and nothing in the port depends on it.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | `wcwidth` in the C block | the C compiler: implicit declaration (XSI, hidden by the `_POSIX_C_SOURCE` the generated C asks for) | a prototype in the C block | library gap (no display width in lib) |

No error from gxc: nothing was refused for memory safety, and no mark was
needed (`do_fold` reads its `Fold`; the line is read-only).

## Counts (`tests/race/count.sh`'s rule)

194 lines, 0 marks, 0 `lift`, 0 restructured lines. Library gaps: no `wcwidth`,
`iswspace` or locale in lib (a C block of three functions), no UTF-8 decoder
(written in G, 30 lines). Invalid UTF-8 is out of the matrix: the original's
`utf8towc` is not reproduced for it.

## Rust (2026-11-25, provisional: no human review)

`rust/src/bin/fold.rs` and `utf8.rs`. Reviewed by an agent that did not write it (not the Rust programmer the protocol asks for) and clippy-pedantic clean. 1 annotation (the writer)
against G's 0: a tie for row 4 without it. `make compare`: C 2.71 s, G 1.43,
Rust 1.38; C is slow because the reference decodes with `mbrtowc`.

**Found by the review, in G and Rust: data loss.** An overlong sequence
(`ab\300\200cd`) decoded to NUL, which ends the line: both ports printed
`ab`. Surrogates wrapped differently. The decoders now refuse overlong forms,
surrogates and past U+10FFFF (glibc's `mbrtowc` accepts the last; not in the
matrix), and `-b -s` no longer asks `iswspace` about bytes above ASCII. The
inputs are in the oracle's runs. The oracle had only valid UTF-8, as the
port's header said; invalid input still has to keep its bytes.
