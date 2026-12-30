# What of real programs the core can express

`make core-cover` (tests/core/cover.py) reads the typed tree of a program
(`gxc -c`) and says, for each function, which features it uses that the core
of docs/project/CORE.md does not model. A feature is **core** (modelled),
**surface** (it lowers to the core with no new rule: the tool's table says
how), or a **blocker**. Nothing is lowered or checked, so a function without
a blocker is an upper bound on what a lowering would cover.

## Predictions (2026-11-27, written before the tool existed)

Over the corpus's eight programs, their own functions (ports and drivers):

1. `strings` blocks the most functions, more than 60% of them.
2. Under 20% of the functions have no blocker.
3. No program is free of blockers.
4. `strings` is also the largest blocker on its own (functions it alone
   blocks).
5. Cells and slabs together block under 5%. Slices and views block more.
6. Struct values (a struct holding references or strings, passed by value) are
   among the four largest blockers.
7. With strings added to the core, the share without a blocker stays under
   half.

## First measurement (2026-11-27, g a783e41)

`make core-cover`, the corpus's own functions (ports and drivers). tinyexpr
is 93 of the 180, many of them one-line test functions, so the share without
it is given too.

| set | functions | without a blocker |
|---|---:|---:|
| corpus | 180 | 60 (33%) |
| corpus without tinyexpr | 87 | 10 (11%) |
| every program with a main in coreutils, examples and tools (47) | 926 | 44 (5%) |

| blocker | corpus: blocks | alone | the 47 programs: blocks | alone |
|---|---:|---:|---:|---:|
| strings | 84 | 22 | 829 | 377 |
| slices and views | 50 | 4 | 286 | 6 |
| struct values | 35 | 0 | 191 | 4 |
| C | 27 | 19 | 78 | 3 |
| errors | 21 | 0 | 232 | 0 |
| enum values | 17 | 4 | 90 | 4 |
| pointers to non-structs | 9 | 0 | 4 | 0 |
| cells | 8 | 0 | 12 | 0 |
| interfaces | 6 | 0 | 3 | 1 |
| lists of values | 5 | 0 | 65 | 0 |
| bound functions | 3 | 0 | 10 | 0 |
| interior pointers | 3 | 0 | 2 | 0 |
| waits | 1 | 0 | 5 | 0 |
| maps | 0 | 0 | 58 | 1 |
| slabs | 0 | 0 | 56 | 0 |
| channels | 0 | 0 | 9 | 0 |

The share without a blocker as blockers are added to the core one at a time,
each the one that frees most: corpus without tinyexpr: strings 36%, slices
and views 51%, struct values 56%, errors 67%; the 47 programs: strings 45%,
slices and views 58%, errors 63%, struct values 71%.

| # | Predicted | Found |
|---|---|---|
| 1 | strings block most, over 60% | **half**: most, but 47% of the corpus's functions |
| 2 | under 20% without a blocker | **wrong**: 33% (11% without tinyexpr) |
| 3 | no program free | held |
| 4 | strings the largest alone | held: 22, then C 19 |
| 5 | cells and slabs under 5%, slices and views more | held: 4% (all cells; no slab in the corpus), 50 against 8 |
| 6 | struct values among the four largest | held: third |
| 7 | with strings, under half | held: 46% (36% without tinyexpr) |

What it says: after strings, **slices and views** are what real programs
need, then struct and enum values and errors. Cells block few functions and
none alone. Slabs occur in one program (gscheme) and in no corpus program,
which has no long-lived state: their case for the
core is soundness (a freed entry behind a name), not coverage.

**How far to trust it.** No function is lowered, so "without a blocker" is an
upper bound. A pointer to a struct asks for nothing by itself: its fields
count where they are used. Method values and conversions may be counted
leniently, and library functions are those a name reaches, which
over-approximates. Generic code is not classified (none in the corpus).

## After strings (2026-11-27, CORE.md 3.19)

| set | without a blocker, before | after |
|---|---:|---:|
| corpus | 60 of 180 (33%) | 82 of 180 (46%) |
| corpus without tinyexpr | 10 of 87 (11%) | 31 of 87 (36%) |
| every program with a main (47) | 44 of 926 (5%) | 424 of 926 (46%) |

The figures are the ones the first measurement gave for adding strings (the
tool takes a blocker out; it doesn't lower anything). Slices and views now
block most in all three sets (50 functions in the corpus, 13 of them alone).
C is alone more often in the corpus (20), 19 of them in tinyexpr, nearly all
one-line wrappers of libm in `te.gx`; the other is fold's `do_fold`.

## After owners (2026-11-30, CORE.md 3.20)

The core now has an owner of strings: `map[int]string` and `cell[string]` stop being blockers
(`cover.py`'s `needs`). A map with another key or value, a slab (its handle is a value the core has no
type for) and a channel still block.

| set | without a blocker, after strings | after owners |
|---|---:|---:|
| corpus | 82 of 180 (46%) | 84 of 180 (47%) |
| every program with a main (47) | 424 of 926 (46%) | 425 of 924 (46%) |

The function counts differ by a few because the tree grew between the runs. In the 47 programs maps block
55 functions (9 alone) and cells 4 (none alone), against 58 and 12 before: most real maps have string keys,
which the core leaves out (a key is copied too, and compared). Owners were never about coverage, as the
first measurement said: the case is soundness of a freed entry behind a name, which the model now tests
(cases c70 to c78, the mutations `owner-*`, the owners' source of tests/core/diff.py).
