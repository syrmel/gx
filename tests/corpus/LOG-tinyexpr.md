# tinyexpr (codeplea/tinyexpr tinyexpr.c, 758 lines of C, 770 of G)

The first arena-shaped program of the corpus: text becomes a tree of small
nodes that is evaluated and let go together. Ported naively, one function at a
time in the original's structure (`tinyexpr/te.gx`). Oracle: the original
built from the fetched source (`ref/te_dump.c`, `ref/tegen.py`,
`sh tests/corpus/tinyexpr.sh`): every string of its `smoke.c` and generated
expressions (well formed, mutated, soup, number edges, nesting around the
depth limit of 512), in four configurations (`TE_POW_FROM_RIGHT`,
`TE_NAT_LOG`) and three seeds: 41,676 expressions, each one's error position
or folded tree and three values, equal bit for bit; and the benchmark mode.

The Fn enum (one variant per arity) stands for the C's function pointers; a
closure (function and context) is a bound function value; `te_free` has no
counterpart; libm is called through `fn C.` (`lib/math` is its own msun port
and need not give glibc's bits). `-(a == 0.0)` was ported as a negated float
and gave -0 where the C negates an int: the oracle's first finding.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | enum variant fields separated by `,`; match arms written `.Name` | E0084 x2 | `;`; `Name(x)` | other (my syntax) |
| 2 | the sorted table of builtins | E1388, E1235: a constant table can't hold an enum variant with fields (a function value) | a `match` on the name: the table and the binary search gone, 35 lines | **restructuring** (language limit) |
| 3 | `[]&Expr.zero(0)`; a local named `args`; `.repeat` on a string | E1209, E1008, E1145 | removed; renamed; `lib/strings` | other |
| 4 | the tree is changed (folding), so every path to a node must be writable | E1109, E1216, E1086, E1270, E1226 (about 20 errors, 4 rounds) | `mut` on 8 bindings and 3 parameters | marks |
| 5 | the parser's state stores functions, nodes and the variables | E2026, E2025 | `gx fix`: 19 marks in 5 rounds; `keep into` on all 7 recursive parser functions, and `keep into` on the public `compile`'s variables | marks |
| 6 | host variables as `&x` of locals (the original's `const double *`) | E1109, E2010 (a local's address can't be kept) | tried a field (`&h.x`: E1051), slice elements (E2007, E2020; kept: E1064), `&f64(0.0)` (E1041); a one-field `struct Num` allocated with `&Num{}` | **restructuring** |
| 7 | the caller compiles each expression in a pool, the variables made outside it | E2011: `compile` stores data it makes through variables | `lookup: variables.clone()` in `compile`: the state holds its own copy, and `compile` needs no mark | **restructuring** (1 line, a copy per compile) |
| 8 | the driver's `fun` and `names` keep what they are given | E2026 | `gx fix`: 5 marks | marks (driver) |

**Refusal 7 is the one that matters.** With the marks `gx fix` wrote, the
module compiled and its API could not be used the way an arena is for: one
tree per request, the host's variables outliving it. Nothing says so until a
caller tries. The message names two ways out ("call it outside the pool, or
keep such state in a cell or map"); the fix that worked was neither.

**A false refusal starts the chain.** The first `into` (refusal 5) is on
`next_token`, at `s.function = fun.f`, a value that may come from a function
returning only named functions. Alone:

    fn pick() ?fn() int { return one }
    fn set(mut s &S) { s.f = pick() }   // E2025: declare it `into s &S`

Nothing is allocated, so nothing can dangle; storing `one` directly is
accepted. `into` then spreads to every caller and to everything the state
holds. Whether the whole chain goes away without this one is not tested.

## Counts (`tests/race/count.sh`'s rule)

770 lines, 23 marks, 0 `lift`. Restructured for the checker or the language:
the builtin table (35 lines), the boxed number (about 8), the clone (1). Rust:
604 lines, 66 annotations (51 lifetimes, 11 `&mut`, 1 arena parameter, 3
`Cell`).

## Rust (2026-11-25, provisional: not reviewed)

`rust/src/tinyexpr.rs` with `bumpalo`: `&dyn Fn` for functions, `&Cell<f64>`
for the host's variables, children side by side in the arena. The oracle's
runs and clippy pedantic pass; four planted bugs are caught. Two places differ
in shape from the C: the right-to-left slot of `factor` is a path of argument
numbers walked from the root (a `&mut` into the tree can't be held across the
loop in the same way), and `te_free` is the arena's reset. The compiler
accepted the port at its first build; the lifetimes are the price (51 of
them). A model wrote it and nobody has reviewed it.

`make compare` (20k expressions x 10, best of 7): C 403 ms, G 374, Rust 403;
3.4, 3.7 and 3.7 MB. Within row 5's limits.
