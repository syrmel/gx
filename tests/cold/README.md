# The cold-model test

How hard is G for someone who has only read the guide? Give a model
`docs/GUIDE.md` and nothing else, ten small tasks (`tasks/NN.txt`, each with
its expected output) and a compiler, and count the attempts it needs.
Not part of `make test`: it needs models.

Run (one model per directory; the model may read only GUIDE.md there):

    d=/tmp/cold-run; mkdir -p $d && cp -r tests/cold/tasks tests/cold/try docs/GUIDE.md $d
    # tell the model: use only GUIDE.md here; solve tasks/01..10.txt in order;
    # test each with  ./try NN file.gx  (at most 8 attempts per task);
    # report what each failed attempt got wrong
    GX=$PWD/tools/gx ...   # try runs "gx run"; its log/ holds every attempt

Attempts are the `log/NN-*.gx` files; `log/*.res` has each verdict.

## Result, 2026-11-08 (0.27.0; haiku, sonnet, opus)

All 30 runs passed. Attempts per task, first attempt right on 24 of 30:

| Task | what it tests | haiku | sonnet | opus |
|---|---|---|---|---|
| 01 push onto a list | `mut l list[int]` | 1 | 1 | 1 |
| 02 swap in a slice | `mut xs []int` | 1 | 1 | 1 |
| 03 method that writes | `mut` receiver | 1 | 1 | 1 |
| 04 return the longer | results need no mark | 1 | 1 | 1 |
| 05 registry of names from a pool | `keep`, `lift`, owners copy | 1 | 2 | 1 |
| 06 tree builder | `into` and `keep` together | 3 | 4 | 2 |
| 07 fill a struct | `mut c &Config` | 1 | 2 | 1 |
| 08 tally into a map | `mut` map | 1 | 1 | 1 |
| 09 new list returned | `list[T]` result | 1 | 1 | 1 |
| 10 callback that writes | `fn(mut &int)` | 2 | 2 | 1 |

What cost attempts, all of them the marks, and all of them named by the
compiler with the fix:

- `x := &Node{...}` is read-only without `mut` (task 06, all three).
- Tree builder: `mut` first, then `into` (it stores what it makes), then
  `keep` on the label (it stores what it was given): one error each time.
- `mut k int` or `mut c Config` on a value parameter changes a copy (07,
  10; haiku and sonnet). It compiled and gave the wrong output, and the one
  diagnostic was "mut isn't needed on 'xs'" at the *caller*, which points
  the wrong way. Fixed at the cause in 0.28.0: `mut` on a copied parameter
  is an error.
- `keep` called with a string made in a pool (05): the message said
  `lift(...)`.

Guide gaps seen: writing through a pointer to a number (`*k = ...`) was
guessed by all three (fixed in GUIDE Level 2), and an inclusive range form.
`try`'s own attempt counter once counted `.res` files too (fixed here).

## Rerun, 2026-11-08 (0.28.0, after `mut` on a copied parameter became an error)

Same tasks and models, a fresh run of each; GUIDE.md as of that commit. All
30 passed again. Attempts per task: all 1 except 05 (haiku 2) and 06 (haiku
5, sonnet 4, opus 2); totals haiku 15, sonnet 13, opus 11 (before: 13, 16,
11). Tasks 07 and 10, which cost haiku and sonnet attempts the first time, took
one attempt each, with a pointer parameter and `*k = *k * 2`: nobody wrote
`mut k int`, so the new error itself was not exercised here (valparam_fail
tests it).

What is left is the tree builder (06), the chain the models name as the
one thing a learner needs whole: a binding from `&T{...}` or from a call
is read-only until `mut` (every run), then `mut parent` is not enough for a
function that stores what it makes (`into`), then `keep` on the string it
stores, each reported with the exact fix. Also seen: `keep` on a list's
`add` with a pool-made name needs `lift(...)` at the call (a list is not an
owner that copies in; a map is, which two runs used to avoid it), and
nothing in the guide says which container to reach for first.
