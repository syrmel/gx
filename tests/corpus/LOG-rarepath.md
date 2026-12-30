# Slips on rare and error paths

LOG-carena found that clang's sanitizers and gxc catch the same seven of
eight lifetime slips, and said what it did not show: every slip lay on the
main path, so nearly any input reached it. A sanitizer needs an input that
reaches the slip; gxc needs none. This measures that difference, and tries
gxc on slips written in G's error idioms, where two of its holes were.

## Design (2026-11-27, fixed before any run)

Four slips of LOG-carena, one of each kind: te1 (a tree kept past the arena's
reset), te3 (the address of a returned function's local), ini2 (a value kept
in the parser's line), ini3 (the arena reset per section while the list keeps
all). ini1 is left out: neither side sees it. Each is put behind four guards
that a host could well have:

| Tier | Guard | tinyexpr host | inih handler |
|---|---|---|---|
| T0 | none (calibration) | every line | every call (ini3: every new section) |
| T1 error | a malformed input | a line that does not compile | an empty value |
| T2 limit | a length | a line over 120 bytes | a value over 100 bytes |
| T3 magic | a keyword | the line `reset` | the section `include` |
| T4 state | a condition over lines | a whole result above 2^53 | a section opened a second time |

What the guard holds: for te1 the only use of the stale tree (the tree is
kept on every line); for te3, ini2 and ini3 the wrong act itself (the
rebinding, the uncopied value, the reset).

C: `carena/te_rare.c` and `carena/ini_rare.c` (`-DBUG`, `-DTIER`).

- *Tests*: clang ASan and UBSan, the arena freeing at reset (the strongest
  mode of LOG-carena), over `tegen.py`'s 3000 expressions, and over inih's
  own `tests/*.ini` and 200 texts of `inigen.py`.
- *Fuzzing*: libFuzzer with the same sanitizers, the host's whole run as one
  input; 5 seeds of 10 minutes each, once starting from the test inputs
  (tinyexpr's in files of 20 lines) and once from nothing. Found out of 5, and
  the median time to the report. The correct builds (`-DBUG=0`) are fuzzed the
  same way.

G: `carena/g/rare/*.gxt`, one program per slip with the guard filled in by the
script, so for gxc the 16 are 4 programs differing in a condition it does not
read. Ten more forms (`carena/g/rare/err_*.gx`) write te1 and ini2 through
`or` with the error, `?`, `error(view)`, `defer`, and `break` or `return` out
of a `pool`. Each must be refused at its `// BUG` line, and with escape errors
off (`-P`, `GX_POOL_DEBUG=1`) panic on the guard's input and run clean on one
that misses it.

## Predictions (2026-11-27, before any code of this was run)

| # | Predicted |
|---|---|
| 1 | gxc refuses all 16 guarded forms, with the code of the main-path slip |
| 2 | gxc refuses all 10 error-idiom forms; if one slips, `error(view)` or `defer` |
| 3 | the sanitized tests find 9 of 16: T1 4, T2 3, T3 0, T4 2 |
| 4 | seeded libFuzzer finds 15 of 16 in 10 minutes; medians T1 under 10 s, T2 under 1 min, T3 under 5 min; the miss is a T4 |
| 5 | unseeded libFuzzer finds at most 12 of 16 |
| 6 | the four T0 slips are each found in under 10 s (median) |
| 7 | the correct builds: nothing found in 50 minutes each |

Committed after part A (everything but the fuzzing) had been run once, from a
scratch directory, so prediction 3 was already scored. The fuzz runs
(predictions 4 to 7) came later the same day (part B).

## Part A (2026-11-27, g 619ab67)

`sh tests/corpus/rarepath.sh`, default sizes and seed; clang's sanitizers.

G: gxc refuses all 30 forms at the marked line, and with its escape errors off
each panics on its guard's input.

C: all 20 slips are reported on their guard's input, none on an input that
misses the guard, and the correct builds are silent on every input. What the
test inputs find (the 3473 expressions as one run; 212 INI texts, one at a
time), and how many of them reach the guard:

| Tier | te1, te3 | lines reaching | ini2, ini3 | texts reaching |
|---|---|---|---|---|
| T0 none | found, found | 3473 | found, found | 189 |
| T1 error | found, found | 2226 | found, found | 1 |
| T2 limit | found, found | 399 | found, found | 90 |
| T3 magic | none, none | 0 | none, none | 0 |
| T4 state | found, found | 30 | found, found | 3 |

12 of the 16 guarded slips. Every one whose guard any input reaches is found,
down to a guard that a single text reaches; the four missed are behind the
keyword, which no input holds.

## Part B (2026-11-27, g 52b3d96)

`make rarepath`: 220 runs of libFuzzer (clang 21.1.8) with ASan and UBSan, up to
600 s each, 30 at a time on 32 idle cores; ten minutes in all, since most runs
end at their first report. The median seconds to the report of five runs, from
the test inputs (seeded) and from nothing (empty):

| Tier | te1 | te3 | ini2 | ini3 |
|---|---|---|---|---|
| T0 none, seeded / empty | 0.03 / 0.03 | 0.03 / 0.12 | 0.02 / 0.02 | 0.02 / 0.68 |
| T1 error | 0.02 / 0.03 | 0.02 / 0.13 | 0.03 / 0.02 | 0.03 / 0.02 |
| T2 limit | 0.02 / 1.67 | 0.03 / 2.18 | 0.02 / 0.51 | 0.02 / 0.61 |
| T3 magic | 2.47 / 0.42 | 6.94 / 2.29 | 31.90 / 104.03 (4 of 5) | 8.16 / 12.80 |
| T4 state | 0.02 / 0.52 | 0.03 / 3.57 | 0.03 / 0.85 | 0.03 / 1.38 |

Every slip was found in every run but one (ini2 T3 from nothing; its slowest
find took 531 s). All reports were the expected kind: heap-use-after-free for
te1 and ini3, stack-use-after-return for te3 and ini2. The correct builds (any
of the four guards) gave no report in ten runs of 600 s for each program, five
seeded and five empty. How many inputs the runs tried is not known: the script
read the wrong lines of the log for it (fixed after).

## Against the predictions

| # | Predicted | Found | |
|---|---|---|---|
| 1 | gxc refuses the 16 guarded forms with the main-path codes | so | held, nearly by construction |
| 2 | gxc refuses the 10 error-idiom forms | so | held |
| 3 | the tests find 9 of 16: T1 4, T2 3, T3 0, T4 2 | 12: 4, 4, 0, 4 | wrong: long values and large results were more common in the generated inputs than assumed |
| 4 | seeded libFuzzer finds 15 of 16; medians T1 under 10 s, T2 under 1 min, T3 under 5 min; the miss is a T4 | 16; every median within these | wrong: no miss |
| 5 | unseeded libFuzzer finds at most 12 of 16 | 16 (one of them in 4 of 5 runs) | wrong |
| 6 | the four T0 slips each found in under 10 s (median) | all under 1 s | held |
| 7 | the correct builds: nothing found in 50 minutes each | nothing | held |

## Where the run differs from the design

- te1's G forms panic on the input that misses the guard too: the tree is kept
  on every line, and the provenance check fires at that store, not at the later
  use. The same holds for every T0 form.
- The `?` form of ini2 needed its handler's parameter marked `into`: gxc
  counts any call's result as data the call may have made, here one that
  returns its own argument.
- The script has a `TIER` 5, any of the four guards, for fuzzing the correct
  builds.

## Reading

gxc's verdict does not depend on how often the slip runs. The sanitizers'
does, and over the tests it came down to whether any input reached the guard:
the generators were written before these guards, to test the ports, and reach
three of the four kinds; all four slips behind the keyword were missed. Ten
minutes of fuzzing closed that gap: it found all sixteen, most in under a
second, from the test inputs or from nothing. (libFuzzer records what strings
are compared with, which is the likely way to the keyword; not checked.) So on
these slips the checker finds nothing that sanitized, fuzzed C misses. What it
still differs in: it needs no fuzzer harness, and it says so before the program
runs.

The limits: the guards and slips were chosen by one author who knew the
generators; four kinds of slip in two small hosts; and for gxc the 16 guarded
forms are four programs differing in a condition it does not read, so the ten
idiom forms say more about it, and they are ten. Nothing here needs a long
input, a structured one, a failed allocation or an interleaving, where a fuzzer
might do worse; none of that was tried.
