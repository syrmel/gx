# Predictions, 2026-11-05 (gxc 0.17.0)

A fresh model (Claude Opus 5.5) read only docs/CONCEPTS.md (as of 3e2356f)
and p01-p32, with the prompt in README.md. Its answers, condensed (verdict,
warnings, output, confidence), each followed by the score against
`expected` of that day. 30/32 verdicts and outputs right, 6/6 allocations;
27/32 with warnings counted.

| | prediction | confidence | score |
|---|---|---|---|
| p01 | ok; `1 10` | high | right |
| p02 | ok; `9 3 4` | high | right |
| p03 | ok; `1 7` | high | right |
| p04 | refused 8: longest outlives the pool | high | right |
| p05 | ok; `x10` | medium: is lift in a loop flagged? | right |
| p06 | ok; `3 3` | high | right |
| p07 | refused 6: out outlives the pool | high | right |
| p08 | ok; `v11` | high | right |
| p09 | refused 3: address of a local returned | high | right |
| p10 | ok; `3` | high | right |
| p11 | refused 3: &xs[0] stored, not passed to a call | high | right |
| p12 | ok; `2` | high | **wrong**: refused 4 (`&a[i]` needs the slice in a mut local; here reached through a pointer). Not in CONCEPTS |
| p13 | refused 9: note stores what it makes, checked through the call | high | right |
| p14 | ok; `3` | medium: where does push grow an outer slice? | right |
| p15 | refused 7: lift doesn't copy what a pointer points at | high | right |
| p16 | ok; `hi!hi!` | high | right |
| p17 | ok; body a0 b0 a1 b1 done | medium: does spawn run at once? | right |
| p18 | refused 8: workers may only read | high | right |
| p19 | ok; `item 1 x 2 2`; label yes, clean no, count no, score no | high | right |
| p20 | ok, warning 8; `5780` | medium | right |
| p21 | ok, warnings 11 and 17; `7999` | low: is a constant literal static? | **wrong**: no warning at 11 (a literal only read is static data). Not in CONCEPTS |
| p22 | ok, warning 10; `2501` | low: does the failure path count? | right |
| p23 | ok; `5 alpha`; namelen no, name yes | high | right |
| p24 | ok; `alpha 0` | high | right |
| p25 | ok; `-128 250`, then a panic at line 6 | medium | **wrong**: `4` (narrowing wraps). CONCEPTS said such conversions panic |
| p26 | refused 10: made in a pool inside the taskgroup | high | right |
| p27 | refused 11: a writer of the same function type (union) | medium | right |
| p28 | refused 4: c isn't mut | high | right verdict; missed a warning at 7 ("mut isn't needed", the opposite of the fix) |
| p29 | refused 9: marks are part of the function type | medium | right verdict; missed a warning at 6 (the same) |
| p30 | refused 6: overlapping arguments (sentence 4) | high | right |
| p31 | refused 5: map changed while looped over | high | right |
| p32 | refused 11: into, data made in the pool (sentence 2) | high | right |

What followed (2026-11-06): CONCEPTS says integer narrowing wraps, that a
literal of constants only read is static, and that `&a[i]` needs the slice
in a `mut` local; the "isn't needed" warnings are held back when a program
has errors, so p28 and p29 no longer have them.
