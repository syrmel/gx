# Predictions, 2026-11-07 (gxc 0.20.0)

A fresh model (Claude Opus 5.5) read only docs/CONCEPTS.md (as of
a9ff002, after today's rules retired: the marks, lists) and p01-p32,
copied alone into an empty directory, with the prompt in README.md. Its
answers, condensed, each followed by the score against `expected` of
that day. 30/32 verdicts and outputs right, 6/6 allocations; 30/32 with
warnings counted (every warning right).

| | prediction | confidence | score |
|---|---|---|---|
| p01 | ok; `1 10` | high | right |
| p02 | refused 4, 5: ys isn't mut | medium: can an immutable second name of a list write? | **wrong**: ok, `9 4 4` (a second name has the view of what it names). CONCEPTS's own example put `mut` on the second name, and it no longer compiled |
| p03 | ok; `1 7` | high | right |
| p04 | refused 8: longest outlives the pool | high | right |
| p05 | ok; `x10` | high | right |
| p06 | ok; `3 3` | high | right |
| p07 | refused 6: push onto a slice (it doesn't grow) | medium | right line, and the reason gxc gave that day: the slice's growth hid the program's question (a value made in a pool, stored outside it). p07's `out` is a list since, and the error at 6 is the pool's again |
| p08 | ok; `v11` | high | right |
| p09 | refused 3: a local's address returned | high | right |
| p10 | ok; `3` | high | right |
| p11 | refused 3: &xs[0] stored, not passed to a call | high | right |
| p12 | refused 4: &hp.items[0] through a pointer | medium | right |
| p13 | refused 9: into, data made in the pool | low: where does data made for an `into` parameter live? | right |
| p14 | ok; `3` | medium | right |
| p15 | refused 7: a pointer made in the pool stored outside | high | right |
| p16 | ok; `hi!hi!` | high | right |
| p17 | ok; body a0 b0 a1 b1 done | medium: does spawn run at once? | right |
| p18 | refused 8: workers may only read | medium: where does the error point? | right |
| p19 | ok; `item 1 x 2 2`; label yes, clean no, count no, score no | high | right |
| p20 | ok, warning 8; `5780` | low | right |
| p21 | ok, warning 17; `7999` | medium | right |
| p22 | ok, warning 10; `2501` | low | right |
| p23 | ok; `5 alpha`; namelen no, name yes | high | right |
| p24 | ok; `alpha 0` | medium | right |
| p25 | ok; `-128 250`, then a panic at 6 | medium | right |
| p26 | refused 10: made in a pool inside the taskgroup | high | right |
| p27 | ok; `2 4` | medium: does Job.f's type (no mut) mean the worker only reads? | right |
| p28 | refused 3: writes through a parameter without mut | high | right |
| p29 | refused 8: poke's type (mut) isn't f's | medium: are the marks part of a function value's type? | **wrong**: ok, `3 7` (a `mut` local of function type takes the join of what it is given). Not in CONCEPTS |
| p30 | refused 5: overlapping arguments (sentence 4) | high | right |
| p31 | refused 4: the map written while looped over | high | right |
| p32 | refused 10: as p13 | low | right |

Against 2026-11-05 (30/32, 27/32 strict): the same verdict score with
every warning right; the misses moved from arenas and conversions to the
marks, which CONCEPTS had said least about.

What followed (2026-11-07): CONCEPTS's example of two names sharing a
slice compiles again (`mut ys := xs`); section 2 says what a second name
may do, and that a struct's fields and a slice's elements need `mut` on
the name written through (as values) while a pointer's, list's or map's
don't; section 4 says the marks are part of a function's type and a
`mut` local of function type takes the marks of what it is given. Found
by it: slices were the one view whose second name couldn't write without
its own `mut`, yet could hand the elements to a writer; since, a slice's
second name writes as a pointer's does, and a `mut` kept on a second name
that is written through draws no warning.
