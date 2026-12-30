# The concepts quiz

Does [docs/CONCEPTS.md](../../docs/CONCEPTS.md) let a newcomer predict what
G does? 32 short programs, each asking: accepted or refused (and where),
warnings, output, and (p19, p23) which functions allocate in their
caller's arena. A reader who has read only CONCEPTS.md answers; the
answers are scored against `expected`, which gxc produces.

- `make check-concepts` (tests/concepts.sh) checks the answer key still
  holds: diagnostics by kind and line, output, `gxc -a`'s yes or no per
  function. A difference means the language moved under the quiz: check
  that CONCEPTS.md still predicts the new answer (or fix it), then
  `make check-concepts UPDATE=1` rewrites the key.
- Taking the quiz: give a reader (a person, or a fresh model with no
  access to the repository beyond these files) CONCEPTS.md and p*.gx, and
  the prompt below. Score each program against `expected`; record the
  answers and the score as `predictions-DATE.md`.

A wrong answer given with high confidence is the finding: a rule a
reader can't derive from CONCEPTS.md. Fix CONCEPTS, or the rule.

## Prompt

    You are taking a closed-book test of how well a language's concept
    document lets a newcomer predict program behaviour. Read only
    CONCEPTS.md and p01.gx..p32.gx; run nothing. Read CONCEPTS.md fully
    first. For each program predict: accepted or refused (line, short
    reason); warnings (line, reason) or none; if accepted, the exact
    stdout; confidence high/medium/low and what CONCEPTS.md left open.
    p19: do label, clean, count, score allocate in their caller's arena?
    p23: namelen, name?

## Results

| date | gxc | verdict and output | allocations | all fields | file |
|---|---|---|---|---|---|
| 2026-11-05 | 0.17.0 | 30/32 | 6/6 | 27/32 | [predictions-2026-11-05.md](predictions-2026-11-05.md) |
| 2026-11-07 | 0.20.0 | 30/32 | 6/6 | 30/32 | [predictions-2026-11-07.md](predictions-2026-11-07.md) |

Run it again when CONCEPTS.md changes much. The programs lean to edge cases (they were
written after reading SPEC.md), so the score is a floor for the common
cases and a probe of the edges, not a measure of how easy G is.
