# jsmn (zserge/jsmn jsmn.h, 471 lines of C, 270 of G without comments)

Ported naively, in the original's structure: the same six functions in the
same order (`init`, `alloc_token`, `fill_token`, `parse_primitive`,
`parse_string`, `parse`), the same branches; the C's `jsmntok_t *` and
`jsmn_parser *` are a `[]Token` and a `&Parser`; a token is an index where C
has a pointer (`alloc_token` returns it, or -1). The two compile-time options,
`JSMN_STRICT` and `JSMN_PARENT_LINKS`, are fields of `Parser`; `tokens == NULL`
(counting) is the flag `counting`.

Oracle, `sh tests/corpus/jsmn.sh` (the original fetched by `fetch.sh`): a
differential test, because the original's `test/tests.c` is a C program on a C
API: the 39 string literals tests.c passes to `parse()` and 600 generated texts
(`ref/jsmngen.py`: valid JSON of every shape, mutations of it, runs of JSON's
characters, `\u` escapes at hex's edges) through the original built with
each of the four configurations' flags (`ref/jsmn_dump.c`) and through the
port (`jsmn/dump.gx`), each parsed counting and with room for 0, 1, 2, 3, 5, 8
and 4096 tokens, so that "not enough tokens" is reached everywhere: the result,
the parser's final state and every token equal; 4 x 639 = 2556 runs. Mutants
(the `toksuper = -1` of the closing bracket dropped; the hex range of `\u`
cut short) are caught; the second was not, until the generator got hex digits
at the edge (`ÿ`, `￿`, `\u0g00`).

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | the driver's `[]Token.zero(room)` | E1101 (unknown type) | `[]jsmn.Token.zero(room)`: a type of a module is written with the module | other |

Nothing in `jsmn.gx` itself was refused: it compiled at the first attempt. The
marks it carries were written from the start as the C's pointer parameters
(`mut p &Parser`, `mut tokens []Token`), not asked for by gxc.

## Counts (`tests/race/count.sh`'s rule)

270 lines, 9 marks (`mut p &Parser` on four functions, `mut tokens []Token` on
five), 0 `lift`, 0
restructured lines, no escape rule involved: a tokenizer holds numbers, not
references. 3.3% of lines are marks, the highest of the ports so far, because
every function writes the parser or the token array (a Rust `&mut`, the same
count on that side, which is what the symmetric rule is for).

## Rust (2026-11-25, provisional: no human review)

`rust/src/jsmn.rs`: `Option<&mut [Token]>` for counting, `Result` for the
error codes, backward scans as `rposition`. Reviewed by an agent that did not write it (not the Rust programmer the protocol asks for) and clippy-pedantic clean. 15 annotations (all
`&mut`) against G's 9.

**The timing does not decide anything.** One Rust source ran 0.46 to 1.15 s
under different loop alignments, one G source 0.53 to 0.67 s, C 0.46 to 0.51;
`make compare` read 470 ms for Rust before the review's unrelated changes and
980 after.

## Profile (2026-11-25)

(Corrects the first version of this log, which said G's time was steady across
alignments: that sweep timed one binary, because `gx` caches a build by the
compiler's path and flags and the sweep changed flags inside a wrapper script.
Align G by calling `cc` on the C that `gxc` writes.)

3000 parses of 200 objects, pinned to a core, best of 7, edits made to the
generated C:

| G build | default | align 16 | 32 | 64 |
|---|---:|---:|---:|---:|
| as is | 671 | 673 | 535 | 532 ms |
| no bounds checks | 460 | 454 | 456 | 460 ms |
| C (the original) | 465 | 490 | 467 | 464 ms |

- **Bounds checks** are the cost: the backward scan for the enclosing token
  indexes with a signed `i` the C compiler cannot bound. In the good layout
  they are 15%, in the bad one 45%. Without them G is C's time in every
  layout. Overflow checks cost nothing measurable.
- Scanning a view `tokens[..p.toknext]` in the G source did not help (538,
  677, 542, 539 ms).
- **Token size** (C 16 bytes, Rust 20, G 40: the port's `int` where C has a
  32-bit `int`): with `i32` fields in a scratch copy (15 casts) token memory
  fell from 6.2 to 4.2 MB on a 760 kB document and time did not move.
