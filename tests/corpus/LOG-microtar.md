# microtar (rxi/microtar src/microtar.c, 376 lines of C)

The second set's second program: a tar library that reads and writes a binary
format through a table of function pointers and a `void *` stream.

## Predictions (written 2026-11-27, recorded here before any G or Rust code)

| # | Predicted |
|---|---|
| M1 | A sanitizer stops the original on some damaged archive |
| M2 | G: at most 15 parameter marks, 0 `lift` |
| M3 | At most 10 lines restructured only for the checker; at most 2 false refusals |
| M4 | A library gap beyond the known ones: seek to a position (`lib/io`'s `File` has only `rewind`), reading octal numbers, copying into a `[]u8` |
| M5 | The naive port takes over 1.5x the C time listing an archive of small files (C's stdio buffers, G's `File` does not) |
| M6 | Peak memory within 1.25x of Rust's |

M1 comes from reading the original; nothing has been run.

For both programs of the second set (B2 is settled here, after lru):

| # | Predicted |
|---|---|
| B1 | At least one compiler bug or false refusal not already listed in CORE.md section 7 |
| B2 | After both ports, `make core-cover` finds slices and views, errors or struct values the largest blocker, not slabs |

## Library, before the port

`io.File.seek(pos) !` is added to `lib/io` (the gap M4 names as known), with
`rewind` now `seek(0)`. Nothing else is added up front.

## Port

`microtar/tar.gx`: the original's functions in its order (398 lines with the
licence header, the original's 376 of C). Its function-pointer table is four
fn fields bound to the open `io.File` where C has `void *stream`; `open`
returns the `&Tar` it makes where C fills the caller's struct; an error is
`error(ErrorKind.Custom, code, message)` with the original's codes, so a
caller reads `err.code`. `unsigned` is `u32` with `+%`/`-%` where the original
wraps. `sscanf("%o")` is a function of its own (`octal`) that does what glibc's
does, found by running it (a sign, white space, saturation at 2^64, truncation
to 32 bits). A raw header is a `[]u8` of 512 bytes with the fields written at
their offsets. `microtar/dump.gx` is the driver.

## Oracle

`sh tests/corpus/microtar.sh`: the original built by clang with
AddressSanitizer, UBSan, `_FORTIFY_SOURCE=2` and `-ftrivial-auto-var-init=zero`
(a numeric field without digits leaves a variable unset, which neither
sanitizer reports: the port starts it at zero) and `-fsigned-char` (the
original reads `char` signed on x86), with a driver (`ref/microtar_dump.c`),
and the port (`microtar/dump.gx`), through scripts of operations on archives
written by the library, generated and damaged (`ref/targen.py`, 900 cases a
seed): each result, the archive's position, remaining data and last header,
every header read and every byte read equal, and every file left behind
equal. Where the original is stopped by a sanitizer the port must print what
the original printed up to there, then fail that operation, and not panic.
One that does not finish in 10 s is left out and counted (a few per 900).
Twenty seeds (18,000 cases): all equal. Eight mutants of the G port (the
checksum's start, no seek back after a header, no padding, no sign in the
octal reader, `rewind` keeping the remaining count, the type read unsigned, a
header made afresh in each round of `find`, the position counted after a failed
read) were each caught on seed 1. The port is also clean on seeds 1 to 4 under
`gxc -P` with `GX_POOL_DEBUG=1`, and under AddressSanitizer and UBSan.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | a field `read fn(mut []u8) !` followed by a newline | E0084 "expected newline or ';' after field" | `;` after the field | **compiler bug**: SPEC 1's rule for where a newline ends a statement lacks a result `!`, so a function type ending in `!` can't end a line (fixed in 0.40.3) |
| 2 | a field named `type` | E0084 | `kind` | keyword, not a refusal |
| 3 | driver: `read_header(t, &out.h)` | E1051 | a local, copied into `out.h` | restructuring, a language rule (`&s.f` is not allowed) |
| 4 | `raw_to_header`, `find`, `read_header`, the driver's `operate`: a string made there stored through a parameter | E2025, E2023 | `into` | mark, correct |
| 5 | `write_file_header`, `write_dir_header`: `h.name = name` on a local struct, `h` then given to `write_header` | E2026 | the header as a literal (7 lines become 2) | restructuring, **false refusal** (as lru's #5) |
| 6 | `close`'s `mut tar` | W1006 | dropped | warning |

## Counts (`tests/race/count.sh`'s rule)

G 297 lines, 22 marks (18 `mut`, 4 `into`), 0 `lift`; Rust 291 lines, 21
annotations (all `&mut`): G has one more. Restructured for refusals: 5 lines
(the driver's local and copy, 3; the two header literals, 2). With `gx fix`
the `into` marks are what it offers.

## Rust (2026-11-28, provisional: nobody has reviewed it)

`rust/src/microtar.rs`: `Tar<S: Read + Write + Seek>` over a `File`, errors
the original's codes in a `Result<_, i32>`, names as byte vectors (a name need
not be UTF-8). Where the original writes padding a byte at a time the port
does too (a failed write leaves the position at the bytes tried: a first
version that wrote it in one piece differed on a full disk). Clippy pedantic
clean. Under the same script oracle, both ports on seeds 1 to 20 (18,000
cases each): all equal.

## Measured (`make compare ONLY=microtar`, best of 3)

| | C | G | Rust |
|---|---:|---:|---:|
| write 20,000 files of 100 bytes | 57 ms | 1.03 s | 1.03 s |
| read them, 20 times | 512 ms | 503 ms | 332 ms |
| peak memory (write) | 1.4 MB | 1.1 MB | 1.6 MB |

Writing is 18x C's in both ports: C's stdio buffers the 412 padding bytes of a
file where each of theirs is a system call. Reading is C's time in G, 0.65x in
Rust.

## `make core-cover` over both second-set drivers

59 functions (lru 18, microtar 41), 4 without a blocker. Errors block 34 (14
alone), slices and views 25, struct values 19, slabs 11 (1 alone), maps 8,
bound functions 6. Strings are in the core and no longer a blocker.

## Predictions against what was found

| # | Predicted | Found |
|---|---|---|
| M1 | a sanitizer stops the original on a damaged archive | held: about 1 case in 70 of the generated ones, by the sanitizers alone |
| M2 | at most 15 marks, 0 `lift` | **wrong** on the count: 22 (a `mut tar` in 15 functions); 0 `lift` held; Rust has 21 |
| M3 | at most 10 lines restructured; at most 2 false refusals | held: 5 lines, 1 false refusal (E2026, two sites) |
| M4 | a library gap beyond the known ones | held: reading octal (`octal`, 38 lines) and writing a string into a `[]u8` (`put`, a loop); the seek gap was the known one |
| M5 | the naive port takes over 1.5x C's time listing | **wrong** for reading: 0.98x; the slow side is writing (18x, and Rust the same) |
| M6 | memory within 1.25x of Rust's | held: 1.1 MB against 1.6 MB |
| B1 | a compiler bug or false refusal not in CORE.md section 7 | held: refusal 1 (the `!` field and the line end) and refusal 5 |
| B2 | errors, struct values or slices the largest blocker, not slabs | held: errors 34 functions, slabs 11 (lru only) |
