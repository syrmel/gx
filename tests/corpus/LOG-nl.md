# nl (toybox toys/posix/nl.c, 79 lines of C, 141 of G)

Ported naively, in the original's structure: a `Nl` struct for GLOBALS, `do_nl`
per line, option checks in `main`, the lines read in a `pool` per line.
Oracle: `ref/nl_ref.c` (the original's statements on stdio and `<regex.h>`),
`sh tests/corpus/nl.sh`: 249 runs (31 option sets x 7 inputs, including a file
without a final newline, an empty file, a missing file, `-`, `-w0`, `-v` negative,
`-l` with `-ba`/`-bt`/`-bp`, `-E` and basic regexes), stdout, stderr and status
equal. A mutant (`>=` to `>` in the `-l` test) is caught.

The host's GNU `nl` is not the oracle: it supplies the newline a last line
lacks, refuses `-w0` and has no `-E`, all of which the original does otherwise.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | `import "../coreutils/common.gx"` | E3002 (no such file) | the path is relative to the file: `../../coreutils/common.gx` | other (my path) |
| 2 | `do_nl(st, line)` | E1087 (cannot use Nl as &Nl) | `st := &Nl{...}`: a struct that a function changes is passed as a pointer | other (declaration shape) |

No escape or mark error: nothing was refused for memory safety.

## Found by the Rust port (2026-11-25)

Two behaviour differences the first matrix did not reach, both in the G port,
now in the oracle's runs and fixed: a line with a NUL (the original handles a
C string: matching and printing stop there; the port printed the rest), and
`-w0 -s ""` (the original's `%*c` pads with at least one space). Kind: port
bugs, not refusals.

## Counts (`tests/race/count.sh`'s rule)

141 lines, 1 mark (`mut st &Nl` on `do_nl`), 0 `lift`, 0 restructured lines
for the checker. Library: `lib/flag`, `lib/io`, `lib/regex` (BRE and ERE
worked as the original's `regcomp` did on the matrix), `lib/strings` for the
padding.

## Rust (2026-11-25, provisional: no human review)

`rust/src/bin/nl.rs` (with `cli.rs`, the counterpart of `lib/flag` and
`lib/io`, and `cffi.rs` for POSIX regcomp). Reviewed by an agent that did not write it (not the Rust programmer the protocol asks for) and clippy-pedantic clean. 5 annotations (`&mut`, 3
of them on `self` or the writer) against G's 1. `make compare`: C 267 ms, G
326, Rust 243; about 1.5 MB each.

From the review: a byte-by-byte NUL scan (`CStr` is faster: fixed), a
`&mut Vec<u8>` that only carried the NUL (gone), `bad regex` worded unlike the
original in both ports (fixed, in the oracle's runs), a closed pipe reported
as a write error (fixed). Known differences, in G and Rust, outside the
matrix: `-w ' 3'` and an overflowing `-v` are refused where `strtol` accepts
or clamps; a message quotes `'` where the original prints it raw; a directory
operand is reported (the original reads nothing, status 0); `>/dev/full` exits
1 (the original 0).

## Profile (2026-11-25)

The G port ran 1.9 times Rust's instructions. About 27% of them were
`line.index("\0")`, added the same day for the NUL fix: the runtime compared
at every position. The runtime now uses `memchr` for a one-byte needle
(`src/emit.c`, `tests/run/strfind.gx`): 326 to 267 ms in `make compare`
(1.34x to 1.09x Rust). Longer needles are as before: a version that used
`memchr` for them too was up to 18 times slower where the first byte is
common. What is left: `"${v}"` of the line number goes through `snprintf`
(28% of the instructions before the fix; replacing it not measured). Bounds
and overflow checks cost nothing here.

