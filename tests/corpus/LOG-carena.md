# C with one arena (the alternative the intended user already has)

The question: what does G's checker catch that C with one arena per request,
careful and run under sanitizers, misses, and what does that C cost? Two
corpus programs with C originals and refusals about memory in their logs:
tinyexpr (one tree per expression) and inih (state kept between handler
calls). picohttpparser allocates nothing, so its arena C is the original.

## Predictions (2026-11-25, written before any code of this)

Eight bug variants, one per memory refusal in the two logs and the C slips of
the same shape (`carena/te_bugs.c`, `carena/ini_bugs.c`).

| # | Predicted |
|---|---|
| 1 | `gcc -fanalyzer` reports at most 2 of 8 |
| 2 | ASan with the arena freeing at reset reports about 6 of 8; with the arena reusing its memory and poisoning it, about 3; with reuse and no poisoning (the usual hand-written arena), at most 2 |
| 3 | at least 2 variants are silent under every sanitizer and only wrong output shows them |
| 4 | gxc refuses the G form of 7 of 8; it accepts the handler that keeps a view of a reused line buffer (nothing is freed, so no memory error: stale data) |
| 5 | the arena version of each C program changes at most 30 lines, fewer than G's marks and restructured lines |
| 6 | tinyexpr in C with the arena is at least 20% faster than the original (403 ms), and so faster than G |

## The run (2026-11-26, g 5496060)

`N=3000 TEXTS=200 sh tests/corpus/carena.sh`; gcc 14.2.1 for `-fanalyzer` and
the unsanitized builds, clang 21.1.8 for the sanitizers (this gcc has no
AddressSanitizer library). The arena builds equal the originals in 24 builds.
The table is the same as that of the smoke run a day earlier (N=300).

C (`-`: nothing reported; output: of the unsanitized plain-arena build
against the correct one):

| Slip | Config | `-fanalyzer` | arena frees | poisons | plain | output |
|---|---|---|---|---|---|---|
| te1: a tree kept for the next expression | | - | use after free | use after poison | UBSan | crash |
| te2: the variable table in the expression's arena | | - | use after free | use after poison | SEGV | crash |
| te3: a variable that is a returned function's local | | - | stack after scope | stack after scope | stack after scope | wrong |
| te4: a name left in one expression's text | | - | use after free | use after poison | - | wrong |
| ini1: the section kept, a view of the parser's buffer | stack, heap | - | - | - | - | wrong |
| ini2: the value kept, in the parser's line | stack | - | stack after return | stack after return | stack after return | wrong |
| | heap | - | use after free | use after free | use after free | wrong |
| ini3: the arena reset per section, the list keeping all | stack, heap | - | use after free | use after poison | hangs | hangs |
| ini4: the previous section in per-call scratch | stack, heap | - | use after free | use after poison | - | right |

The stack check (`detect_stack_use_after_return`) is on; clang has it on by
default, gcc does not.

G (`carena/g/`): gxc refuses 7 of 8 (te1 E2004, te2 E2005, te3 E2035, te4
E2005, ini2 E2013, ini3 E2005, ini4 E2005), and with its escape errors off
`-P` panics on each of the seven. ini1 is accepted and prints the first header
only: nothing is freed, so it is no memory error, and the data is stale.

## Time and memory

tinyexpr's benchmark (`te_dump.c bench 10` over 20,000 generated expressions,
as in `make compare`): `-O2`, best of 7 runs taking turns, one machine.

| Build | Best | Worst | Peak memory |
|---|---|---|---|
| C, the original (`malloc` per node) | 407 ms | 423 ms | 3.1 MB |
| C, one arena, reused | 373 ms | 390 ms | 3.1 MB |
| C, one arena, freed at each reset | 373 ms | 391 ms | 3.4 MB |
| G | 383 ms | 398 ms | 3.4 MB |
| Rust (`bumpalo`) | 414 ms | 446 ms | 3.4 MB |

The arena makes C 8% faster. Its distance to G (3%) is within the spread of
the runs. inih's benchmark only counts calls and allocates nothing, so it has
no arena build to time.

## Lines changed for the arena

- tinyexpr: none in `tinyexpr.c`. `te_arena.h` is 11 lines without comments,
  most of them renaming `malloc` and `free` around the original, and a caller
  replaces `te_free` by a reset. An owner of the source would instead delete
  `te_free` and change its allocations.
- inih: none in the library. The original driver keeps nothing, so there is no
  "before" for a handler that does; of the new driver, about 6 lines are the
  arena (its field, an allocation, three copies, the release).
- The arena itself, `arena.h`, is 93 lines without comments, written once.

G, from the ports' logs: tinyexpr 23 marks and about 44 restructured lines,
inih 3 marks and 11 restructured lines (some forced by the language, not the
checker).

## Against the predictions

| # | Predicted | Found | |
|---|---|---|---|
| 1 | `-fanalyzer` at most 2 of 8 | 0 | held |
| 2 | ASan: about 6 freeing, about 3 poisoning, at most 2 plain | 7, 7, 4 | wrong for poisoning and plain |
| 3 | at least 2 silent under every sanitizer | 1 (ini1) | wrong |
| 4 | gxc refuses 7 of 8, accepts the reused-buffer view | so | held |
| 5 | at most 30 changed lines in each, fewer than G's | 12 (tinyexpr), about 6 (inih) | held, with the caveats above |
| 6 | C with the arena at least 20% faster than the original, and so faster than G | 8% faster; level with G | wrong |

"Plain" counts any report, a crash caught by the sanitizer included; two of its
four are stack errors, which the arena's mode does not affect.

## Reading

On these slips, clang's sanitizers and gxc find the same seven, whichever of
the three ways the arena is written, and both miss the stale view of a reused
buffer. The arena C is small, no slower than G, and takes fewer changes.

What this does not show: every slip lies on the main path, so nearly any input
reaches it. A sanitizer needs such an input and gxc needs none, and that
difference is not measured here. Nor is what ships: gxc's refusal needs no run,
while the C binary built without sanitizers printed wrong output, crashed or
hung on seven slips (ini4 gave the right output by luck) and reported nothing. The slips were written by the author of the comparison,
one per refusal in the two logs and their C neighbours, so the set leans
towards what gxc is known to refuse.
