# G: how it is tested

Every kind of test and check G runs, what each one catches, and how to run
it. `make test` and `make check` are the gates; the rest are targets of
their own, opt-in because they take long or need other tools. Scripts are
in `tests/`; each starts with a comment saying what it does and which
variables it honours.

| Command | When | Time (32 processors, 2026-11-28) | Needs |
|---|---|---|---|
| `make test` | every change | `-j8`: ~30 s | cc; clang and python3 for the smoke fuzz and tcc for one step (a skip without them fails unless allowed, below) |
| `make check` | before a commit | runs `-j8` itself: ~3 min (`JOBS=` changes it; `make check-all` is serial: ~12 min) | cc; tcc (`TCC=`); clang and python3 for some steps |
| `make nightly` | once a day (cron) | ~4.5 h by default (2026-12-30) | everything the opt-in targets need |
| the opt-in targets below | long runs, large `N=`/`SEEDS=` | seconds to hours | as listed |

**Skips fail unless allowed** (`tests/skip.sh`, 2026-11-30). A step that
can't run for want of a tool says so through that script, which exits 1
unless the caller allowed the cause: `ALLOW_SKIP="clang chez"` (spaces or
commas; `all` allows every one). An allowed skip prints
`SKIPPED (clang): ...`; the nightly lists the allowed skips it saw in
SUMMARY (`skips.log`). So a green run never means "didn't look" unless its
caller said that was fine. Causes: `python3`, `clang`, `gcc` (and gcov),
`tcc`, `cargo`, `go`, `chez`, `docker`, `network` (the corpus originals:
only "no network" is a skip: a pinned file that changed, tests/corpus/fetch.sh
exit 1, fails), `asan` (no compiler with AddressSanitizer), `msan`, `glibc`
(check-regex's oracle is glibc's `regexec` with `REG_STARTEND`), `sqlite-h`,
`microhttpd-h`, `gxc`, `valgrind`, or a tool's own name (`analyze`). Who allows what:
CI's `test.yml` installs what `make test` needs but chez-scheme, and allows
`chez`; `musl.sh` allows `clang asan glibc msan chez gzip` for the Alpine
image; `macos.yml` allows `tcc gzip chez linux glibc`; the nightly allows nothing (a tool that is missing there is a
failure, and docker has its own note). On a machine without a tool, set the
causes in the environment. Both gates
use fixed seeds, so a failure is a regression, never a new find; the fuzz
targets with `FROM=` look for new ones. The parts of `make test`
(`test-compiler`, `test-tools`, `check-prov`, `smoke`, `check-checks`) and of `make check`
(`check-tcc`, `check-clang`, `check-opt`, `check-warnings`, `check-cnames`, `check-mutate`, `check-fuzz`, `coverage`) are independent
targets, so `make -j` runs them side by side. Inside them, e2e, difffuzz,
fmtfuzz, fuzz, growfuzz, mutate and sched run their programs `JOBS=` at a
time (default: one per CPU) and report in a fixed order.

Every harness has a time limit, so a hang fails instead of stalling a
gate: `lim` (tests/lib.sh) around each program in e2e, fuzz, difffuzz
and gscheme, and `tests/limit.sh SECONDS` around the other harnesses in
the Makefile, which kills the harness's whole process group (servers it
started included) when the budget runs out, or on ^C. `gx test` gives
each test 60 s (`-t`).

**`make nightly`** (tests/nightly.sh; `DAY=`, `SEEDS=`, `BATCH=`,
`OPTIN=`, `JOBTIME=`, `GUARD=`): fuzz, growfuzz, difffuzz (also with `GEN=lang`) and crashfuzz on
fresh seeds (from day number × 1,000,000, so each day's are new and replay with `FROM=`) in batches
until each has its seed count (what 2400 s covered on 2026-11-29: 290,000, 245,000, 46,500,
70,000 and 224,000; `SEEDS=` sets all of them); the time is what that takes, and `GUARD` seconds
(default 3600) kills a fuzzer that takes longer; libfuzz for 600 s per target (`LIBTIME=`; the
targets side by side; its corpus kept between nights); fmtfuzz with 20 rounds; constfuzz
from the day's base with its switch off in turn (`--mutant each`,
section 9), for
10,300 seeds (batches of 100, side by side; from 2026-11-04 to 2026-11-29 it ran for a
time budget on one core, since fixed counts of 500 and 20,000 had left the newest code the least
fuzzing; the counts now are what that budget covered, and the seeds are still new each day); sched with 200 seeds; the opt-in checks of section 6, check-sched and check-selfhost,
where a missing tool is a failure, not a skip (except docker: without a
daemon check-musl is a `skip` line in SUMMARY); bench saved for comparison;
`make compare`, its table in `compare.md` (figures in `compare.tsv`), so
every night has a dated C/G/Go table, failing if a G time over C's is more
than 30% above its median over the last 5 nights (`tests/regress.sh`), and
slow again when `tests/gate.sh` reruns it 60 s later (since 2026-12-28, after
two one-off rows; `compare.tsv` keeps the first figures, `compare.log` both.
The gate dates from 2026-11-06, when overflow checks made spectral norm 3x
slower and the night said ok); and `mutate.sh` with `FUZZ=500`, which fails the night on
status 2 (section 3; status 1, rules stricter than run time needs, is
reported only). A budgeted fuzzer's SUMMARY line ends with its last batch's
own counts. Each job's log, the
failures it left in fuzz-failures/ (moved) and a SUMMARY go into
`nightly/YYYY-MM-DD/`; it exits 1 if a job failed. Every job has a time
limit: `JOBTIME` seconds (default 1800), `GUARD` for the fuzzers; a
job that hangs is killed, fails with "killed after Ns" and the night goes
on. Inside a job, e2e, fuzz and difffuzz bound each program they run
with `lim` (tests/lib.sh: `LIMIT=` seconds, default 60, then SIGKILL): a
hang fails and names the program (fuzz keeps it as a seed, difffuzz
reports "hangs"); the other harnesses don't yet.

## 1. `make test`: the compiler and tools work

- **Stage goldens** (tests/run.sh): `tests/lex`, `tests/parse` and
  `tests/check` through `gxc -t`, `-p` and `-c`, against golden output.
  A `*_fail.gx` must fail and its stderr is the golden `.err` (so every
  compile error's wording and position is pinned); a `*_warn.gx` must pass
  with the golden warnings. `tests/allocs` through `gxc -a`: where each
  function allocates in its caller's arena. `tests/cbound` through `gxc
  -u`: every crossing into C, a module's too. `tests/ast`: the AST built by hand in C and by
  the parser must print the same. `sh tests/run.sh -u` re-blesses
  (review the diff); `make bless-ast` rewrites the hand-built AST's golden.
- **End to end** (tests/e2e.sh): every `tests/run/*.gx` compiled to C,
  built with `cc -std=c11 -pedantic -Wall -Wextra -Werror` (generated C
  must be warning-free), run with `NAME.args`; stdout must match
  `NAME.out`, or for a `*_panic.gx` the program must exit 2 with the
  golden `NAME.err`. A run in which no program ran fails.
- **Examples** (tests/examples.sh): the programs in `examples/` built with
  `gx` and checked for their behaviour.
- **The guide and the spec** (tests/guide.sh, `make test`): the programs in
  docs/GUIDE.md and docs/SPEC.md compile. The guide's code is indented blocks,
  the spec's fenced ones; a block is checked when it holds a
  `fn main(` or the line above it is `<!-- gx:check -->` (an empty `main` is
  added if missing); `<!-- gx:skip -->` excuses one that can't stand alone.
  Unmarked fragments are only counted in the summary line: that number is
  the unchecked part.
- **Document links** (tests/doclinks.sh, `make test`): every relative
  markdown link in README.md and docs/, and every
  `docs/...md` path written in a tracked file, names an existing file.
- **The licence** (tests/licence.sh, `make test`): LICENSE is Apache-2.0 with
  the LLVM exception, NOTICE names the holder and points to
  RUNTIME-EXCEPTION, the VS Code extension says the same licence, and a tracked file with someone else's copyright notice is in
  THIRD-PARTY.
- **The manual** (tests/manpage.sh, `make test`): docs/gx.1 passes
  `mandoc -Tlint` (when mandoc is installed), and every option, subcommand
  and environment variable in `gxc -h`, in tools/gx's usage text and in the
  runtime's `getenv` calls is in it.
- **Where facts live** (tests/docs.sh, `make test`): every make target is in
  this file, every `lib/*.gx` in SPEC section 13 with a status (stable or
  experimental), every document is listed
  in docs/README.md, and the READMEs state no version but `gxc -V`'s.
  And the concept budget (tests/concepts.budget): the keywords, builtin
  functions, settings, escape rules, errors and warnings counted in the
  source equal the budget's numbers, so adding one means editing the
  budget in the same change.
  And the guide's examples: every built-in function and every method or
  property in SPEC section 10 appears in a code block of GUIDE.md, or in
  tests/guide.speconly with the reason it is left to the reference (a name
  that is listed and shown, or listed and unknown, fails too).
- **Tools**: `gx` itself (tests/gx.sh: build, run, the cache, the compiler
  picked per mode), `gx test` (tests/gtest.sh against tests/gtest/out, and
  `gx test lib` runs the library's own tests), the language server in a
  scripted session (tests/lsp.sh), `make install` into a temporary prefix
  used from outside the checkout (tests/install.sh; `make uninstall` removes
  what it put there).
- **Formatter** (tests/fmt.sh): `gxc -f` on every `.gx` in the tree must
  parse to the same AST and be a fixed point; `tests/fmt` holds golden
  cases; `gx fmt -l` must find nothing to change in lib, examples, tools
  and coreutils.
- **Style findings** (tests/vet.sh): `gxc -v` on `tests/vet/*.gx` against
  the `.want` (each rule's shapes and the near misses it leaves alone), and
  the findings in lib, examples, tools and coreutils per rule against
  `tests/vet.floor`: a new finding fails, and so does a count below the
  floor (lower it). A language feature that retires a shape gets a rule
  in `src/vet.c`, its case in `tests/vet/rules.gx`, and a floor.
- **Runtime behaviour**: output buffering modes reach pipes when they
  should (tests/stdout.sh); `GX_MAX_MEMORY` stops a loop that grows
  outside pools at the allocating line (tests/maxmem.sh); a map's tables and
  entry blocks go back whichever way an arena ends (normal end, `break`,
  `continue`, `return`, an error, nested pools, `lift`, slabs, a task's end,
  `parallel`) and stay bounded under churn in a pool that lives for the whole
  run (tests/mappool.sh over tests/run/mappool.gx and mappoolchurn.gx, under
  `GX_MAX_MEMORY` and, where it builds, AddressSanitizer; mappoolhome.gx: a
  map in an outer pool written from inner pools; mappoolchurn counts arena
  chunks, which nothing reuses under a sanitizer, so check-san skips it: the
  net for any change that moves map memory into pools); the C header
  (POSIX macro, `-s`, the `gx-link` line).
- `check-prov` (section 3), and `smoke`: a short run of the fuzzers and
  differential tests (`fuzz`, `growfuzz`, `difffuzz` and others; which and how
  many: the Makefile), always on the same seeds (sections 3 and 4).
- **The checks, broken on purpose** (`make check-checks`,
  tests/breakchecks.sh): each case gives a check nothing to look at (an empty
  directory or program list, a stand-in gxc that refuses everything, emits C
  that doesn't compile, or ignores a mutation switch) and the check must fail
  with its message. Cases (about 36 in `make check-checks`): e2e, sched,
  analyze, constfuzz, fuzz, difffuzz, faults, edgefuzz, provrace, core_g,
  core diff, falseref, the skip policy (`tests/skip.sh`: a missing tool, the
  oracle libc, the network down, a changed pinned file), libfuzz, growfuzz,
  csv, maphash, decimal, regex, gzip, crashfuzz, netns and fanout's DELAY.
  `make check-checks-slow` (tests/breakchecks.sh `--slow`, run by the
  nightly) has the ones that take seconds or need go: hostile with no
  connection, latency with a gcron that prints garbage, markdown with no
  mutant, a corpus driver whose generator writes nothing, chat with no
  traffic, irbench with a saved row that wasn't measured and with a fall to a
  hundredth. **Not covered yet** (the check was fixed from reading, with no
  case of its own): book, coreutils, httpd (the soak's statuses and
  httpd_idle.py's 201), sqlite (gcron's status), sqlsvc (the stop status),
  the corpus drivers' own counts but tinyexpr's, compare's empty-output and
  parse guards, the nightly's summary and skip line. (regress and irbench
  have cases.) A new check that can end up looking at nothing gets a
  case.

  **Who checks the break cases** (`tests/reverts.sh`, run by the nightly and
  by hand, not by `make test`: it takes about 80 s a commit): for a commit
  that added cases, it puts back the files the commit modified (not
  breakchecks.sh, not src/) and runs both tiers: each added case must fail.
  One that passes tests nothing, or something else. On the five commits of the
  audit (2026-11-30, 38 cases) all failed without their fix but five, none
  a gap: two test a file their commit added (skip.sh), one guards behaviour
  that was already right, two came after their fix (checked with
  `CASES_FROM=`). Those that pass without their fix, each with its reason
  (the guard came in an earlier commit; the file is new), are listed in
  `tests/reverts.known` and shown as "known", not hidden; one that is not
  listed fails the nightly. The chain stops there, on purpose: reverts.sh is about 70
  lines whose failures are visible (a missing line, a count), and a check of
  it would be as long as it. **What this does not see:** inline checks that
  are not `broken` cases; a fix in src/ (gxc stays as built); a fix that
  comes with no case (the rule is that it comes with one); a case that
  fails for the wrong reason on the old script (printed as "fails
  differently", not judged); the cases themselves being the right ones (they
  were written by whoever wrote the fix, from the same understanding).

## 1a. CI

GitHub Actions (`.github/workflows/`), on every push and pull request to
main:

- `test.yml`: `make test CC=gcc` and `make test CC=clang` on ubuntu-latest
  (python3, clang, tcc and iproute2 installed). Required. The tests that
  want a network namespace of their own use `unshare -rn` and fall back to
  the host's loopback when a runner refuses it; the log says which.
- `musl.yml`: `make check-musl` (docker/musl.Dockerfile). Required.
- `macos.yml`: `make -k test CC=clang` on macos-latest, with GNU `timeout`
  and `nproc` from coreutils. Not required, so a failure shows red and blocks
  nothing. Programs known to fail there are listed in `tests/known.macos`:
  they still run, and one that passes fails the job. macOS is where the
  `poll()` fallback runs other than under tcc.

Not in CI: fuzz budgets and `make nightly`, which run on the maintainer's
machine, and the comparisons that need go or chez-scheme. The actions are
pinned by commit SHA (dependabot proposes updates).

## 2. `make check`: more compilers, and the checks below

`make test`, then:

- **Other C compilers** (`check-tcc`, `check-clang`): gxc itself built
  with tcc (`gxc-tcc`) runs the goldens and e2e again; e2e and examples
  built with tcc, and e2e with clang (`-Werror` too), and `check-ubsan`
  (section 4).
- `check-asan` (in check-clang): tests/asan built with AddressSanitizer:
  C overrunning one arena object into the next must be stopped
  (the arena's redzones under ASan), clean programs must run clean.
- `check-sched` and `sched.sh` build with nowait's backstop
  (`-DGXR_CHECK_NOWAIT`): what the checker accepts as `nowait` must never
  switch tasks under any seed, and a `nowait` function let past the checker
  (`GXC_MUTATE_MARKS=nowait`) must trip it.
- `check-opt`: e2e built `-O1`, `-O2`, `-O3`, `-Os`, `-O2 -flto` and
  `-O2 -fno-strict-aliasing` (the other passes build `-O0` or under
  sanitizers; gcc 14 miscompiled a bool in an enum's payload at `-O1` and
  every one of them passed; `-O3` and `-Os` each found a warning under `-Werror` the first
  time, fixed in the emitted C).
- `check-warnings` (tests/warnings.sh, about 10 s): the C of every program
  under gcc's and clang's extra warnings (`-Wconversion -Wshadow
  -Wcast-align -Wnull-dereference -Wlogical-op -Wformat=2
  -Wstrict-aliasing=2`, clang's `-Wcomma -Wconditional-uninitialized`, and
  more; the list is in the script, with what is left out and why). The
  findings must be exactly the reviewed ones in tests/warnings/expected,
  each group with its reason; `-u` writes the new keys. First run: 30
  findings, one a real shadow in lib/time's C (fixed), the rest reviewed.
- `check-cnames` (tests/cnames.sh, 3 s): 168 names that are C's (keywords,
  libc functions and macros, fixed-width types, the runtime's own `gxr_`
  names) used as G locals, parameters, struct fields, enum variants,
  functions and methods; what gxc accepts must build with `-Werror` under
  gcc and clang and print what the G says. Clean the first time: the
  emitted names are prefixed.
- `check-mutate`: `mutate.sh all` (section 3). `check-fuzz`: `fmtfuzz`
  (section 4), 30 `difffuzz` programs (section 4), `sched.sh` with 10
  seeds (section 5).
- `coverage` (tests/coverage.sh, section 3): line and branch coverage of
  the checker and the escape analysis, held at `tests/coverage.floor`.

## 3. The escape rules: memory safety without a collector

The checker rejects programs where a value could outlive its pool
(SPEC 9.2). These check that it is right, from three sides.

- **`make fuzz`** (tests/fuzz.sh, tools/fuzz.gx; `N=`, `FROM=`): random
  programs full of pools, pointers, slices, maps, cells, channels, bound
  functions, interface values (of a type whose method keeps what it is
  given and of one whose method doesn't) and tasks, and loops over maps whose bodies overwrite, delete,
  store out and read the entry they are on (the loop reads it in place,
  SPEC 9.4), and read-only views of all of it (`&Box` parameters,
  receivers and results without `mut`, a read-only `[]Row` of a struct
  with a slice field, `[][]string` and `[]&Box`, a read-only `&Slot`
  matched in place, an interface holding a read-only `&Box`, immutable
  interface locals;
  one seed in four leans on them), and stores of what `!T` calls made,
  through parameters (one seed in eight is made of such stores from bare
  pools: a mode of its own, since one refused line refuses a whole program;
  added with hole 7, whose shape the generator had not made). Every one gxc
  accepts is built with
  AddressSanitizer and `gxc -P` and run: a memory error or a provenance
  panic is an escape the checker missed (kept in `fuzz-failures/`). A run of
  50 or more fails if under 3% are accepted (`MINOK=`): it would be checking
  nothing. Needs python3, for the marks.
- **Total switches** (the build): the switches of src/esc*.c, src/borrow.c
  and the type classifiers have no `default:`, so a node or type kind added
  to the compiler fails the build (`-Wswitch`) until each says what the kind
  is, itself or through a group of src/kinds.h. Holes 3, 7 and 8 were a kind
  nobody had decided about, falling to a `default:`. A new switch over a
  kind lists its cases the same way. This makes the question get asked; it
  does not check the answer.
- **`tests/types_test.c`** (`make test`): the type classifiers (one table,
  src/tclass.c: a kind's row answers every question) over every
  type built from the leaves and constructors to depth 3: wrapping a value in
  a struct, enum, `?T` or `!T` changes nothing about what it holds,
  containers hold what their elements do, and the narrower classes imply the
  wider.
- **`make check-meta`** (tests/meta.py, about 10 s; needs python3): the
  metamorphic escape test. Every expression on every line that tests/check
  and tests/core/g expect an escape error on is replaced, one at a time, by a
  form with the same value (an `if`, a `match`, an `or`, a `!T`, a generic, a
  literal, a name declared just before), and the line must stay refused (or
  the error move). A second pass, over the tests of what a local holds,
  rewrites the lines *without* an error into forms that give a value a place
  that starts at no local (`if`, a literal, a generic), and every refused line
  must stay refused: on the compiler before hole 11's fix it reports three
  tests. Known gaps are listed with their reasons in
  tests/meta.expected; a new one fails, and is run under `-P` and
  AddressSanitizer if accepted. Run against the compilers before holes 7 and 8
  were fixed (`--gxc`), it reports both; its first run found hole 9. Not made:
  forms through a named struct or enum, a function value, an interface or a
  channel, which need the value's type written out.
- **`tests/stores.sh`** (in `make test`): `gxc -j` on tests/store/*.gx against
  their .j files: each way of storing, how deep the value and the place are and
  what J said. A store that stops being listed, or is judged otherwise, fails.
- **`tests/listhome.sh`** (in `make test`): the ways older memory reaches a
  local whose lists the checker takes to live in its pool (INVARIANTS, "A place
  has a known lo"): gxc refuses each at its marked line, and with the escape
  errors off each panics.
- **`tests/samegxc.sh OLD NEW [DIR]`** (by hand): two gxc binaries give the same
  exit status, messages and C for every .gx file of the tree, or of DIR, plain
  and `-P`. For a change meant to change nothing.
- **`make check-grammar`** (tests/grammar.sh, about a minute; needs python3):
  `tools/grammar.ebnf` against the parser, both ways. Each production's
  `@parse` function must exist in src/parse.c; the token stream of the
  files listed in tests/grammar.corpus (every file of the repository that
  parses: `sh tests/grammar.sh -u` rewrites it) must be in the grammar; N
  sentences made from the grammar (`N=` for more) must parse with
  `gxc -p`, and so must mutated sentences (a token deleted, doubled, swapped
  or replaced) that the grammar still accepts: the grammar is neither wider
  nor looser than the parser. docs/GRAMMAR.md is made by `sh tools/grammar.sh`
  and checked to be current. The report also counts the mutants the grammar
  refuses and the parser accepts (a directive line without its separator, a
  parser leniency such as `fn(keep mut) int`; 98 in 1,200), and holds that
  count to tests/grammar.floor at the default `N` and `FROM`: more fails (a
  new gap between grammar and parser), fewer fails until the floor is
  lowered.
- **`make check-core`** (tests/core.sh, about 2 to 3 minutes; needs python3):
  the executable model of CORE.md (tests/core/core.py), written from
  that document and not from the checker, so the two can disagree.
  `tests/core/cases/*.core` are small programs with the verdict the
  calculus gives, and each names the rules whose removal must make the
  model's interpreter fault (`# fault-under:`): every rule of CORE.md
  section 3 has a case, or the check fails. Then N generated programs
  (default 5000; `N=200000` for a long run): every one the model accepts
  must run without a fault, which is the theorem. A fault is printed as a
  program. `python3 -I tests/core/core.py mutations` lists the rules.
  The interpreter also runs two **oracles** that test the lemmas of
  CORE.md section 8: Contract(A) is evaluated on the real heap at every
  call, and every `let` value must satisfy the `(r, S, lo)` the checker
  recorded. Then `core.py enum`: a bounded exhaustive search (every body of
  up to two statements for every signature of arity 1, and of arity 2 for the
  type pairs of `--pairs`, then every scenario main that calls one of them, and
  every main that binds the result of one function's call and gives it to another, and
  every main that gives, binds and calls a function through a value of its own, a wider and a
  narrower type, the same search with a list or a map of pointers as the parameter and in the mains, a
  taskgroup with one spawn of a library function at the top, in a pool inside the group, or with the group in a pool,
  `parallel` with a library function as the worker, behind a wrapper or a spawn, calls of functions of two
  parameters with arguments that overlap (K), a loop over a collection with one action in its body, a view of a list with an action and a use, and strings: the first phases again with a `str` and a struct that holds one),
  with branch coverage of the checker and a **kill table** (`KILL=1`, by hand, about two hours: arity 1, after a
  run with no rule off, then each rule switched off in turn, each run stopping at its first fault). All are killed
  by the search alone but two lists in core.py: `CASE_ONLY`, which the search shows at no size tried and a
  hand-written case does (`join`, `odd`, `new-keep`, `arg-keep`), and `REDUNDANT`, which the core does not need
  (with the reason: the case check does not ask for a case, the kill table expects them to survive). `ENUM=` sets
  the size of the standing run (about four minutes). The nightly also searches `--arity 2 --pairs NN` with no rule
  off (`make check-core-pairs`): a fault there once went unseen, because only mutated runs reached that size and
  any fault counted as a kill.
  Last, `tests/core_g.sh` runs the same cases written in G
  (`tests/core/g/*.gx`, by hand: G lifts strings and slices, not
  pointers, and needs `mut`, so each header says how it differs). gxc must
  refuse each with the code in its `// expect:` line; for an escape rule,
  gxc with every escape error off (`GXC_MUTATE=all`) must accept it, and
  `-P` must then catch it: the harm the model shows, shown in G. One only a
  sanitizer catches, or that runs clean, is listed in tests/core_g.expected
  with its reason; an unlisted one fails, and so does a stale entry.
  Then `tests/core_diff.sh` (`tests/core/diff.py`, `tests/core/emit.py`):
  core programs are emitted as G (every reference field `?&T`, a load unwrapped with
  `or { panic("nil") }`, `mut` where G's read-only pointers need it, a program with a nil
  argument or a `lift` of anything but a string skipped; one struct as an enum read by `match`, and a program that writes it skipped; function values, as G's `fn(..)` types and a `widen` identity where a type is
  widened), checked by gxc, and classified by the model's verdict and gxc's. A fixed
  sample of the enumerator, of the string programs (`--source str`, one in `SEVERY`) and of the reassignment
  programs, and the hand cases, run in about a minute; `EVERY=8 DIFFN=200000` is
  the long run (`make check-core-long`, in the nightly). The reassignment programs (CORE.md 3.18) are
  a source of their own (`--source vars`): one part in `VEVERY` of them runs, another part each `DAY`, and
  `--every K --offset 0..K-1` runs all of them as K parallel parts (68 000 programs in about 3 minutes as 24). `tests/core/diff.expected` lists the classes with the reason each is expected; a
  class not listed fails (a new disagreement, or an emitter error: a program the model accepts that
  gxc refuses with a type rule), and so does a program gxc accepts, the model refuses, and that
  `-P` or AddressSanitizer then catches (a hole in gxc).
- **`gxc -P`, `make check-prov`**: provenance checks compiled into the
  program. After every assignment, `let`, push, extend, map store, slab
  `add` and return, and on the arguments of `spawn`, it panics if what was
  stored or given points into a pool (or a task's arena) that ends before
  the place it went, or is a local's address stored anywhere but a local;
  slices' storage is checked after growth.
  With `GX_POOL_DEBUG=1` freed pools are kept and remembered, so storing a
  pointer into one panics. check-prov runs every e2e program with `-P`
  (all must still pass: no false alarms) and `tests/prov`, programs that
  smuggle pointers past the checker in `C {}` blocks (each `_panic` one
  must panic, the others run clean).
  A return may give a local's address only if the local is older than
  the call (a pointer parameter returned, `fn id(p &S) &S { return p }`
  called as `id(&s)`): the function notes the list of tracked locals as
  it was entered, and the return's check skips those (until 2026-11-02 it
  panicked, a false alarm).
  A task's argument is checked against its group's arena; a local's address
  may be given if the local was declared in that arena or an older one.
  Harms it doesn't see: a local of a block inside the taskgroup that is in
  no pool of its own, given to a task (a local is tied to an arena, not to a
  block), and a store made inside C (both in `tests/mutate.expected`).
  Inside a task the check follows the arenas the task's group was opened in,
  and so on up to the first task. Until 2026-11-28 it did not, and saw no
  store a task made of or into what was in its spawner's pools (`mutate.sh`
  with `FUZZ=500`, seeds 20784000441 and 20785000163). Still unseen, with no
  program known to reach either: memory of a pool the spawner entered after
  the spawn, handed to the task later; and a task's own memory once the task
  has ended (it isn't remembered as freed).
  Finding a pointer's owner walks the arenas' chunks one by one, so under
  `-P` only each chunk is twice the last, up to 64 MB (since 2026-11-28; on
  the compare programs, measured with caps of 16 and 256 MB, json went from
  37x plain G's time to between 1.1x and 1.25x, picohttpparser from 19x to
  2.3x). The cost still grows with what is kept (1 GB of small strings:
  2.8x). Arenas also reserve more than without `-P` (a loop of pools needing
  5 MB under `GX_MAX_MEMORY` needed 8; 125 MB of kept strings reserved 192,
  1 GB 1.1 GB), so a program close to its `GX_MAX_MEMORY` may panic under
  `-P` only.
- **`make edgefuzz`** (tests/edgefuzz.sh): testing at the edge, after
  self-organized criticality. A system at its critical point flips on
  one small change, and an unsound rule lives where the verdict flips,
  so the probes go there. From programs gxc accepts (tests/run, and with
  `FUZZ=n` tools/fuzz.gx's after markup.sh), drop one `mut`, `into` or
  `keep`, or unwrap one `lift(`, a site at a time (`PER=` sites a file,
  `SEED=`). A mutant gxc rejects is a *flip*: the mark was needed and the
  checker saw it. A mutant gxc still accepts is a *survivor*: the mark was
  unneeded (gxc warns), or a rule is missing, and it is built with `-P`
  and run under `GX_POOL_DEBUG` and AddressSanitizer; a provenance panic
  or a memory error fails the run and keeps the mutant in
  fuzz-failures/edge-*.gx. So does one gxc accepts and then can't build.
  The run also fails if tests/run, or the fuzz programs (under 3% of 50 or
  more), give nothing usable. The report gives the flip rate per operator,
  the edge's density (2026-11-08, 133 programs: 83% to 100% by operator, no
  unsound survivor). A mark that never flips is one
  nothing checks. Different from `marksmut` (that mutates the compiler's
  rules and asks whether a test notices; this mutates programs and asks
  whether the compiler does). In the nightly with the day as seed.
- **`make mutate`** (tests/mutate.sh): tests the tests.
  `GXC_MUTATE=n` turns escape error n of src/esc*.c off (`all`: every
  one); each `tests/check/*_fail.gx` gxc then accepts is built with `-P`
  and run under `GX_POOL_DEBUG=1`, AddressSanitizer and (with threads)
  ThreadSanitizer, and must fail. A rule whose removal goes unnoticed has
  no test that does the harm it prevents. `tests/check/run*_fail.gx`
  break one rule each and run the bad code; two tests that break rules
  stricter than run time can see are listed as safe in the script. Every
  rule has a test that fails at run time without it except rule 16
  (`&a[i]` of a slice whose address is taken elsewhere): what it prevents
  is a write lost in the slice's old array, which stays valid memory, so
  neither the sanitizers nor `-P` can see it.
  The three oracles are reported apart: `-P` runs first, so a program only
  a sanitizer caught is one `-P` missed. `tests/mutate.expected` lists the
  tests known to be like that, each with its oracle and why; one not listed
  fails, and so does a listed one `-P` catches with every rule off. Without
  clang the listed ones are skips (cause `clang`).
  `FUZZ=n` adds fuzz programs (marked by `tests/markup.sh`) rejected only
  for escapes: those that run clean show rules stricter than needed (where
  they could loosen). From the marks (2026-11-06) to 2026-11-28 `FUZZ=`
  added next to none, unnoticed (4 of 500 programs on 11-09, 0 of 500 on
  11-28): the programs weren't marked, so they were rejected for that.
  Exit status 2: a test ran clean, `-P` missed what isn't listed (a fuzz
  program only AddressSanitizer catches included; one only ThreadSanitizer
  catches is a race), a list entry is stale, or under 5% of 50 or more fuzz
  programs are usable. Status 1: only fuzz programs ran clean.
- **tests/invariants.sh** (in `make test`, under a second): every escape
  error of src/esc*.c has its section in docs/project/INVARIANTS.md, and each
  section lists exactly the `tests/check` programs whose errors change
  when that rule is switched off (`GXC_MUTATE=n`).
- **`make coverage`** (tests/coverage.sh, in `make check`, about 40 s): gxc
  built with `--coverage` into `cov/` runs the goldens, e2e, the examples,
  the fuzz smoke, `mutate.sh all` and constfuzz with each of its
  switches, and compiles every tools/*.gx; `gx` there has a cache of its own
  (`cov/cache`), so what is measured doesn't depend on what ran before or
  beside it; gcov's line and branch coverage of
  src/check.c, the escape pass (src/escape.c and src/esc_*.c, a floor each) , src/borrow.c and src/emit.c (96% of lines, 89% of
  branches on 2026-11-07) must stay at or above
  `tests/coverage.floor` (a ratchet: raised as tests add coverage, never
  lowered; the script says when it can go up). `cov/uncovered.txt` lists
  every line no test runs: the list to read for missing tests. Needs gcc
  and gcov (skipped otherwise). Reading it the first time found a hole
  (REVIEW-ASK.md, hole 1).
- **`tools/errcat.py`** (python3): finds every message in src/*.c with the
  code its call site names, pairs it with a golden example, merges it into
  docs/ERRORS.md and writes src/diag.h from it. An entry saying "none in the
  goldens" is a message no test pins. **`tests/diag.sh`** (`make test`;
  python3 only for errcat's `--check`) holds the codes: diag.h and the doc
  agree, every code in src is live, the codes no golden shows stay at or
  under `tests/diag.floor` (a ratchet, lowered as tests are added), and
  `gx explain` answers.
- **`make growfuzz`** (tests/growfuzz.sh, growfuzz.py): random loops run
  under `GX_MAX_MEMORY`; one that grows past the limit must have had the
  growth warning (warnings on programs that didn't grow are counted: the
  lint is conservative).

## 4. The generated C and the formatter

- **`make check-ubsan`**: every e2e program and example built with
  clang's UndefinedBehaviorSanitizer: the C gxc writes has no undefined
  behaviour (G has none: integer overflow panics, or wraps where written, SPEC 5.2).
- **`make difffuzz`** (tests/difffuzz.sh, difffuzz.py; `N=`, `FROM=`,
  `BUILDS=`): random programs of integer arithmetic at every width and
  floats, conversions, if expressions, short circuits, compound and
  element stores whose operands log the order calls run in, and reads of
  a constant table (`ks`, static data: index and a read-only `[]int`
  parameter). Built with
  cc -O0, cc -O2, clang -O2, clang with UBSan and tcc, they must print the
  same and exit the same: C leaves evaluation order open and lets
  compilers fuse float operations; G does neither. (It found clang's FMA
  contraction under `-march=native`, and gcc 14 at `-O2` bounding
  `snprintf("%.*g")` wrongly, so printing a float overran a buffer, and
  gcc 14 folding `0.0 - B` to `-B` for a B it can negate, a conversion
  or `c ? 9.5 : 0.0`, a -0 for B = +0: every float subtraction goes
  through `gxr_fsub_f64`.)
  Past failures, fixed, are kept in `tests/difffuzz/` and run through the
  same builds by `make check` (`KEPT=tests/difffuzz`). The builds include
  `cc -O3 -flto`. `GEN=lang` (2026-11-08) takes the programs from
  tools/fuzz.gx instead (structs, enums, `match`, maps, slabs, lists,
  strings, options, interfaces, tasks; marks written by tests/markup.sh):
  the checker refuses most on purpose (about 9 in 10), the rest are built
  every way and compared (a run of 50 or more fails under 3% compared); 2,300 seeds found no difference but did show gcc
  refusing the C of `list([p, q])` (a pointer element: `const T *` spelled
  "pointer to pointer to const"), which clang only warns of and fuzz.sh
  builds with. `make check` runs 100 seeds, the nightly its seed count.
  A generated program must not depend on timing: two tasks writing one
  map make its key order the order of the writes, so `t_map` yields
  where it once slept 1 ms (a nightly failure, 2026-11-14, seed
  20771049823: under load the timer won). `sleep` is still generated
  in a taskgroup body (tools/fuzz.gx, `block`), the same kind of race if
  a task prints.
- **`make check-faults`** (tests/faults.sh, tests/faults/shim.c; `MAXK=`,
  `LIMIT=`; cc): an `LD_PRELOAD` shim fails the K-th `write` or stdio write
  (EIO), `read` (EINTR) or `fread`, `open` or `fopen` (EMFILE) or `malloc`
  (NULL) of each tests/run program without threads, K spread over the calls
  it makes (30 values per function; 200 in the nightly). No signal, no hang;
  exit 0 only with the stdout of the run without the fault; a nonzero exit
  only with something new on stderr. Finds go to
  `fuzz-failures/fault-NAME-FUNC-K.txt`. A run that injects no fault fails.
  Programs that print the error
  they handle are in `tests/faults/expected`, those whose own plumbing is the
  test in `tests/faults/skip`, each with its reason. Not covered: `accept`,
  short reads and writes, the network programs.
- **`make check-emut`** (tests/emut.py, tests/emut.expected; python3, cc,
  tcc if there is one; `EMUT_LIMIT=` seconds per run): mutation testing of the
  generated C's run-time checks. Each `if (COND) gxr_panic(line, "msg")`
  is dropped in turn (all its per-type copies at once) and tests/run's
  programs, panic tests naming the message first, must show the
  difference: the same stdout and exit status as the golden means the check
  survived, which is a missing test or a reviewed reason in
  tests/emut.expected (a new survivor fails, and so does a reviewed one that
  is killed now). Not mutated:
  checks written as a block, and what the emitter writes around them.
- **`make crashfuzz`** (tests/crashfuzz.sh, crashfuzz.py; `N=`, `FROM=`,
  `LIMIT=`; clang and python3): mutants of the tree's programs (tests/lex,
  parse, check, run, prov, marks, lib, examples, coreutils: bytes flipped,
  deleted, inserted, moved or truncated; tokens deleted, doubled, swapped or
  replaced by a keyword or a bracket; now and then a depth bomb) through gxc
  built with ASan and UBSan, in every mode that reads a program (to C, `-f`
  `-i` `-a` `-u` `-w` `-v` `-p` `-c` `-t`). The oracle: exit 0, or exit 1
  with a message; a signal, a hang, another status, a sanitizer report or a
  silent failure is kept as `fuzz-failures/crash-SEED.gx` with the reason.
  500 mutants in `make check`, 224,000 in the nightly. A find replays
  with the seed (the script's header says how).
- **`make check-longnames`** (tests/longnames.sh, longnames.py; `PER=`,
  `LIMIT=`; clang and python3; about 10 s, in `check-fuzz` and the nightly):
  every tests/parse and tests/check `_fail` program with its names grown to
  255 bytes (the longest E0086 allows): one name at a time (`PER`, default
  4), every name at 255, every name at 64; through gxc built with ASan and
  UBSan in `-c`. Accepting or refusing is fine; a sanitizer report, a signal
  or a hang is a find (`fuzz-failures/longnames-*`). It reaches an error path
  only as far as the programs do: iface_list's overflow needed an interface of
  several long methods, which no `_fail` program had until
  tests/check/iface_long_fail, so a message that wants a shape no test has
  stays for crashfuzz.
- **`make fmtfuzz`** (tests/fmtfuzz.sh; `ROUNDS=`): every `.gx` in the tree
  re-indented at random, with trailing blanks and doubled blank lines,
  must format to exactly what the tidy file formats to.
- **`make check-analyze`** (tests/analyze.sh, about 30 s; needs clang;
  in the nightly): clang's static analyzer over the C gxc writes for every
  program (the runtime, the library's C blocks and the program's own C).
  Findings are keyed by .gx file and line (through #line) or, in the C
  gxc writes itself, by function, and must be exactly the reviewed ones
  in tests/analyze/expected, each with its reason there; `-u` writes the
  keys found to review. C the analyzer can't compile, or a run of it that
  fails, is the finding `analyzer failed`; no program to analyze fails.
  One marked `? ` there may or may not appear: the
  analyzer reports some findings on some runs only (mapborrow's borrow
  record in the 2026-11-04 nightly, gone on four runs since). First run (2026-11-03): 66 findings, 47 kept as
  reviewed (deliberate tests/prov programs; the coroutine runtime's stack
  nodes, checked clean with ASan's stack-use-after-return; read_file's
  fseek on pipes; invariants the analyzer can't see), three fixed (a
  select arm read its value before testing the channel closed; read_file
  called fread once more at the end; gx bind leaked when popen failed),
  and dead stores left to G (deadcode off).
  **What clang does not cover.** It takes a path through a loop 4 times
  (`-analyzer-max-loop`) and drops it at the next, silently. Since
  2026-11-28 integers are formatted by a digit loop, so behind a print of an
  integer the analyzer knows, of more than 4 digits, nothing is reported:
  of a double free planted there, 1234 shows it and 12345 does not. Four
  false alarms stopped being reported with that change (listed in
  tests/analyze/expected); how much of the tree lies behind such a print is
  not known. A clean run therefore says less than every path was looked at.
  Any loop over a count it knows ends a path this way: in plain C (clang
  21.1.8), a double free behind a `do` loop of 4 iterations is found and
  behind 5 not; behind a `for` loop, 3 and 4. `check-san` and `-P` run the
  code and are not affected.
  **`make check-analyze-gcc`**
  (`ANALYZER=gcc tests/analyze.sh`, tests/analyze/expected-gcc, nightly):
  gcc 14's `-fanalyzer` on the same C; the arena invariant it can't see in
  four places (reviewed), fdgrow's pipes held until exit, and one pipe helper
  made robust.
- **`make check-san`** (in `make check` and the nightly): every e2e
  program and example under clang's UBSan at `-O2`, ASan with UBSan at
  `-O2`, MSan with origins at `-O2`, and TSan at `-O1`. The three stack
  overflow tests (`E2E_SKIP`) stay out, because a sanitizer takes SIGSEGV
  for itself, and `stack` under TSan, whose bigger frames overflow its
  64 MB. valgrind (`E2E_PRE="valgrind -q --error-exitcode=99"`) was tried
  and isn't in it: it reports every program with tasks, misreading the
  runtime's stack switch, and ASan and MSan cover the rest.
- **`make check-gxc-san`** (the nightly): gxc itself built with ASan and
  UBSan (`gxc-san`; check-san sanitizes the programs gxc makes, not gxc),
  running the goldens, e2e, `tests/wait.sh` and `tests/effects.sh`, then
  `-e` and `-i` over every `.gx` in the tree: the index runs the checker
  on programs with errors too, the paths the goldens reach least.
  tests/gxcsan.sh is the run, shared with the next.
- **`make check-gxc-msan`** (the nightly): the same with gxc built under
  MemorySanitizer, which finds reads of uninitialized memory (ASan does
  not). It found three (a parser struct's first token, a literal's value);
  one made a gcc build and a clang build of gxc print different
  diagnostics. Skipped when clang has no MSan runtime.
- **`make check-selfhost`** (`NEW=`, `REF=`, `FUZZ=`): two gxc binaries on
  every `.gx` file and generated programs, in every mode, must agree byte
  for byte (for a gxc written in G, or any rebuild).

## 4a. Untrusted input to the library

- **`make libfuzz`** (tests/libfuzz.sh; `TIME=` seconds per target, `T=`
  one): coverage-guided fuzzing with clang's libFuzzer, AddressSanitizer
  and UBSan, in process. Each `tests/libfuzz/NAME.gx` defines `fn
  target(data string)`; `harness.c` includes the program's C and calls it
  with every input (copied, with the NUL after it every G string has).
  A crash, memory error, panic, hang (5 s) or 2 GB is a find, kept in
  `fuzz-failures/libfuzz-NAME-*`; the corpus grows in `fuzz-corpus/NAME`
  from `tests/libfuzz/NAME.seeds`. Targets: `json` (parse, and encode is a
  fixed point after one round), `time` (date strings, then format), `csv`
  (parse in two dialects; what it accepts, `write` prints and parse reads
  back as the same records), `regex` (compile and find on any bytes; a match
  lies in the text, `matches` agrees with `find`, and where glibc is
  reliable the span is libc's, in process through a C block: glibc isn't
  asked about backslashes, anchors, stacked repetition, counts over 99 or
  brackets under ICASE: it takes memory exponential in `a++++...+`). The
  nightly runs each for 600 s, side by side. A long run by hand: `TIME=3600
  sh tests/libfuzz.sh 2>&1 | tee libfuzz.log` (about four times `TIME`; a
  find in one target doesn't stop the next; the per-target libFuzzer log,
  `fuzz-corpus/bin/libfuzz-NAME.log`, is overwritten by the next run). A
  find shrinks with `fuzz-corpus/bin/libfuzz-NAME -minimize_crash=1
  -runs=20000 -exact_artifact_path=OUT FILE`; the shrunk input goes into
  `tests/libfuzz/NAME.seeds/` with a `test` beside the fix. A target that
  finds something ends its process, so that night it fuzzed less than its
  share: run it again after the fix. Found so far: `time.parse` took a
  signed minute or second (`3:-5`) and overflowed in `mi * 60` (2026-11-08).
- **JSONTestSuite** (github.com/nst/JSONTestSuite, not vendored) through
  `gjq`: all 95 `y_` files accepted, all 188 `n_` rejected, nothing crashes
  (2026-11-01; before, 12 `n_` were accepted and 100,000 nested arrays
  overflowed the stack).
- **check-httpd** sends framing two servers could read differently
  (Content-Length with Transfer-Encoding, two Content-Lengths, `Name :`,
  folded lines) and must get a 400, and a CR LF in a header value must not
  start a header.

## 5. Tasks and threads

- **`make check-sched`** (tests/sched.sh; `SEEDS=`): `GX_SCHED_SEED=n`
  makes the scheduler run a random ready task and tasks yield at random
  after channel sends, receives and spawns (replayable per n). Every
  tests/run program with tasks runs FIFO and under n seeds: it must exit
  the same and print the same lines in any order (`tests/run/NAME.sched`
  blanks what legitimately depends on order). check-fanout and
  check-httpd also run under three seeds. A program that names tasks and
  doesn't build fails the run, and so does a run with no task program.
- **`make check-nowaitmeta`** (tests/nowaitmeta.sh): what `gxc -w` says
  never waits is marked `nowait` in every tests/run program: they must
  still be accepted and give the same output with nowait's backstop.
- ThreadSanitizer runs in `make mutate` for programs with threads;
  `parallel` work that writes what workers share is a race it reports.

## 6. Real programs against references (opt-in)

| Target | Checks | Needs |
|---|---|---|
| `check-coreutils` | the 30 G coreutils, and grep against GNU grep (`UTILS=grep`: 355 cases, flat memory on 1 and 4 MB), against GNU coreutils, case by case, in fresh directories | python3, GNU coreutils |
| `check-csv` | lib/csv against Python's csv module (`N=`, `SEED=`): tables Python writes (hostile fields, four delimiters, two quote characters, minimal and full quoting, LF and CRLF) read the same; the same tables with characters inserted or removed fail in G wherever Python (strict) fails, and agree where both read (G alone refuses a quote in an unquoted field, which Python takes as data); G's writer's bytes equal csv.writer's, and Python reads them back; some tables through a FIFO a few bytes at a time (every read short). Memory: flat at 20,000 and 400,000 records (one record per pool), and a quote left open stops at `max_record` (peak under 128 MiB on 60 MB). Also in `make smoke` (`N=300`) | python3 |
| `check-math` | lib/math against the C functions it is ported from (FreeBSD msun), bit for bit on 100,000 inputs per function (all bit patterns, exponents near one, [-750, 750]); NaN payloads aside. `tests/math/golden` holds msun's checksums; `sh tests/math.sh -u` downloads msun (`tests/math/msun.sh`) and blesses them. Also in `make smoke` | python3 (`-u`: curl, gcc) |
| `check-regex` | lib/regex against libc's regcomp and regexec, and against a reference written for the test (`N=`, `SEED=`): random patterns, built as a tree and written in both syntaxes (basic and extended, ICASE on some), on random texts, must give the same leftmost-longest span in lib/regex, in the reference (POSIX's sets of end positions, over the tree) and in libc. glibc is wrong in places (its `^`, `$` and `\b` next to a newline and in a repeated group): where libc alone differs and the pattern has an assertion, it is counted, not failed; the reference decides. The same patterns with a character inserted, removed or changed outside brackets: the refusals must agree except for the ones lib/regex documents (a lone `)` in an extended expression, back-references, a repetition of an anchor, glibc's lenient intervals) and spans must agree where both accept. Also in `make smoke` (`N=150`) | python3 |
| `check-maphash` | the adaptive map hash (`#maphash adaptive`, the default) with `GX_HASH_SEED` known (`N=`): int keys made by inverting the integer hash to share one index slot (tests/maphash/gen.py) are inserted, looked up and half deleted; the default build must switch the map to SipHash once (`GX_STATS` says so) and print what `#maphash sip` and `fast` print, and those two must not switch; 300,000 strided ints and 100,000 strings must switch nothing | python3 |
| `check-gzip` | coreutils/gzip.gx against GNU gzip (`N=`, `SEED=`): inputs of seven shapes at `-1 -6 -9`, and members joined, expand to the same bytes; what G writes (inputs at `-1 -6 -9`, and 520 files whose sizes sit on the thresholds where the window slides, the lookahead runs out, a block fills or a match is longest, in four contents) is read back by gzip and Python and is within 5% of gzip's size; then the edge (as `edgefuzz`): every file made by flipping one bit of a valid `.gz` or cutting it short must end the same way in both (accepted or refused; a refused file never crashes or hangs G, and where both accept the bytes agree) | gzip, python3 |
| `check-markdown` | lib/markdown.gx against the CommonMark spec's own examples (spec.json of `SPEC_VERSION`, 0.31.2, fetched once into `$XDG_CACHE_HOME/gx`, not vendored; `MD_SPEC=FILE`): 504 of 652 pass, and the 148 that don't are listed in tests/markdown.known with a reason (raw HTML, reference link; `other` fails the check); a failure not listed, or a listed one that passes, fails it. `MD_LIST=1` prints the failures, `MD_UPDATE=1` rewrites the list. Then the edge (as `edgefuzz`): 800 single-character mutants (a `*`, `_`, backtick, bracket, `>`, `-`, `#`, tab or break deleted, doubled or swapped) of real documents must give well-formed HTML in time, and thirteen shapes made to be quadratic or deep (20,000 nested brackets, 150 KB of emphasis openers, 5,000 nested quotes, 1,500 nested lists, a 1 MB line) must be prompt. `N=`, `SEED=` | python3, curl once |
| `check-decimal` | `decimal` arithmetic against Python's decimal module, digit for digit | python3 |
| `check-httpd` | examples/gkv over HTTP, soaked by parallel clients while its memory is watched, stopped by SIGTERM | python3, curl |
| `check-net-valgrind` | the tests of lib/net's datagrams (tests/run `udp`, `unixgram`, `unixstream`, `net`, `udpbuf`, `netlinemax`, `netport`; `TESTS=`; `--max-stackframe=32768`, or valgrind reads a task switch as a stack shrink and calls the scheduler's reads invalid) run again under valgrind, which fails on a read of memory never written: an uninitialised `sockaddr_storage` (an unbound Unix sender) passed every golden for a day. Skipped (cause `valgrind`) without it | cc, valgrind |
| `check-udp` | lib/net's datagrams under load (`N=`): a million to three sockets that share a port (`listen_udp_shared`), a pool per datagram; at least 99% arrive and memory stays flat (2 MB) from a tenth of the way to the end; one datagram over `::1` (skipped, cause `ipv6`, when the namespace's loopback has no `::1` (`/proc/net/if_inet6`); with one, any failure fails). In a network namespace of its own | cc |
| `check-syslog-quick` | the slice of check-syslog that runs on every `make check` (about 20 s, most of it building; `N=`): three transports at once (each message once, counters add up, the socket file gone), a message with no host, a full queue, a TCP line over `-m` (the connection goes on), a replay stopped by a long line, a failed listener that leaves no socket file. In a network namespace of its own | cc |
| `check-syslog` | examples/gsyslog started for real in a network namespace (`N=`): three transports at once (every message exactly once, counters agree, the socket file gone after SIGTERM), filters, a message with no host (the first word is the tag), rotation that fails (said, not counted), 5000 messages through the buffer (each counted once), a queue of 4 under a burst (drops counted, the identity `received = filtered + written + every drop` holds), a sink that fails (`/dev/full`) and is repaired, rotation, a message that forges a line, a line over `-m`, connections over `-c`, a TCP line over `-m` (the connection goes on after it), a line left unfinished by a silent sender (`-I`), a stale socket file, a replay stopped by a line over `-m` (status 1), a failed listener that leaves no socket file, bad options | cc |
| `check-syslog-bench` | examples/gsyslog over udp, unix and tcp, unpaced, at three message sizes and once with the sink `/dev/null` (`N=`, `SIZES=`, `MODES=`, `BYTES=`): messages and MB a second until the collector is idle, what it wrote and dropped, what the kernel lost (UDP), resident memory a tenth of the way and at the end, and its peak. A measurement; it fails on an empty result, counters that don't add up, a message lost on unix or tcp (the sender waits there: all N must arrive), or memory growing over 4 MB. The sender (tests/syslog/send.gx) exits 1 when a send fails, so every script that runs it hears of it. rsyslog, syslog-ng and Fluent Bit are not run | cc |
| `check-syslog-compare` | examples/gsyslog against rsyslog, syslog-ng, Vector and the OpenTelemetry Collector (`N=`, `SIZES=`, `MODES=`, `BYTES=`, `COLLECTORS=`; `FETCH=1` downloads the last two, pinned and checked by SHA-256, tests/syslog/fetch.sh; the nightly sets it by default, `FETCH=0` turns it off), the same sender, messages and file sink, defaults for queues and batches: messages a second until idle, lost, CPU time a message, peak and growing memory over udp, unix and tcp; then a corpus of 30 malformed messages (tests/syslog/malformed.txt) and a canary: does each survive, how many lines a message became, did a message forge a line, how many output lines hold a raw control byte. A measurement; it fails when a collector dies or writes nothing. Skips (causes `rsyslog`, `syslog-ng`, `vector`, `otelcol`) where one is missing | cc, rsyslogd, syslog-ng, curl (FETCH) |
| `check-syslog-ref` | examples/gsyslog and its Go and Rust references (tests/syslog/ref, standard library only) do the same: byte-identical output and equal counters on sample.log, N generated lines (tests/syslog/gen_lines.py, hostless 3164 messages among them), the malformed corpus over udp, unix and tcp, with `-m 100`, and a replay (`-F`): a line of exactly `-m` passes, one over ends it with status 1. The guard that makes the speed comparison a comparison of the same program | go, cargo, python3 |
| `check-syslog-langs` | the three of them: lines of code (whole, and G without the features the references lack), clean build time, binary size, then tests/syslogcompare.sh with each on all cores and pinned to one (`taskset -c 0`, `GOMAXPROCS=1`): messages a second, CPU a message, memory, the malformed corpus. A measurement; written by one author, G first (tests/syslog/ref/README.md) | go, cargo, python3, taskset |
| `check-hostile` | examples/gkv against clients that hold its connections (tests/hostile.py: slowloris, idle keep-alive, stalled large bodies) under a 1,024-descriptor limit; about 20 s | python3 |
| `check-chat` | examples/gchat against a Go load client, and the Go reference server on the same number of cores (GOMAXPROCS) | go; ~10,200 open files (CONNS=10000 by default) |
| `check-fanout` | examples/gfan under h2load, against a Go version (ports 7100 and 7101 must be free) | go, h2load; ~3,100 open files |
| `check-book` | a long-lived pointer graph (an order book) each way G can hold one (pointers, maps, slices with free lists, `slab[T]`), against Go | python3, go |
| `check-sqlite` | the gcron and gstore pipeline against SQLite | SQLite's C library and headers |
| `check-sqlsvc` | examples/gsql, an HTTP service over SQLite: its routes, data kept across a restart, and fast requests answered during a slow query (`blocks`) | SQLite's C library and headers, python3 |
| `check-gscheme` | examples/gscheme on tests/gscheme/*.scm, against Chez Scheme where it is installed (also run by examples.sh) | chez-scheme (optional) |
| `check-bind` | `gx bind` bindings from C headers, imported and run | clang |
| `check-aarch64` | `make test` and `tests/sched.sh` (`SEEDS=`, default 10) on aarch64 under qemu-user, in an arm64 Alpine image, with every time limit times `SCALE=` (default 10; `LIMIT_SCALE`): the assembly stack switch and the calling convention really run. Not memory ordering: x86-64 hosts give the stronger one, so threads still need hardware. Stops at once, saying how, when no arm64 container runs | docker, binfmt_misc with qemu-user for arm64 |
| `check-musl` | the tests in Alpine (musl, BusyBox) and the datagram tests under valgrind, also linked `-static`; the distroless gcron image | docker |
| `check-latency` | gcron wakes at the start of each due second: its wait on its own and the program through a pipe, never early, never over `LIMIT=` ms (default 50), for `N=` seconds (default 10) | python3 |
| `check-concepts` | the concepts quiz's answer key (tests/concepts/README.md): what a reader of CONCEPTS.md is asked to predict about 32 programs (refused where, warnings, output, what allocates) still holds; `UPDATE=1` rewrites it | |
| `check-corpus` | the corpus's ports (tests/corpus/README.md) against the originals: toybox's nl, fold and paste against the original's own logic compiled from tests/corpus/ref/ (256, 286 and 426 runs of the same arguments and inputs, stdout, stderr and status equal); inih against its own 14 baselines and 2400 differential runs of generated INI texts through the original built with each configuration's flags; jsmn against 2556 runs (the inputs of its tests and generated ones, four configurations, parsed counting and with room for 0 to 4096 tokens). tinyexpr against 41,676 expressions through the original in its four configurations, trees and values equal bit for bit. picohttpparser against the original over 414,610 results (its tests' literals and generated, mutated and truncated messages and chunked bodies), and a program that keeps headers past their buffer's pool must be refused. outyet against the original Go program through 83 scenarios a seed (a fake repository it polls and a client of its server; SKIPPED without go). The last five fetch the originals once by pinned commit (`tests/corpus/fetch.sh`) and say SKIPPED without the network. The Rust ports (`tests/corpus/rust`) go through the same runs (the inih, jsmn and tinyexpr counts double; picohttpparser's includes both ports), and the benchmark modes of those four are compared once; without cargo they say SKIPPED. lru (the second set) against the original Go program through 601 scripts of cache operations and its benchmark (SKIPPED without go). microtar (the second set) against the original C built with AddressSanitizer, UBSan and `_FORTIFY_SOURCE=2`, through 900 scripts of archive operations on archives written, generated and damaged (about 1,790 differential runs with both ports; where a sanitizer stops the original, the ports must print what it did up to there and then fail, never panic; SKIPPED without python3 or sanitizers). Then, `carena.sh` (`tests/corpus/LOG-carena.md`): tinyexpr and inih with their allocations in one arena equal the originals under the sanitizers, eight lifetime slips in C get a table of what `-fanalyzer`, the sanitizers and the output say of them (printed, not asserted), and their G forms are refused at the marked line (or, the one gxc accepts, print stale data). Then `rarepath.sh` (`tests/corpus/LOG-rarepath.md`): four of those slips behind a guard on a rare or error path; gxc refuses the 20 G programs made from them and ten forms written through `or`, `?`, `error`, `defer`, `break` and `return`, each panicking on the guard's input with escape errors off; each C slip is reported by the sanitizers on that input and not on one that misses the guard; and a table says which of them the test inputs find (printed, not asserted). `make rarepath`, opt-in (about 10 minutes on 30 cores), fuzzes the C variants with libFuzzer. Last, `provcorpus.sh` (about 80 s on 32 processors) runs the ten drivers from nl to microtar again, side by side, with their G programs built under `gxc -P`, a provenance panic failing the driver, and fails if `tools/gx` built without `-P`; it runs with `GX_POOL_DEBUG`, so a use of a pool already freed panics too, except in lru's two benchmark runs (over 400 s with it), which run without. Then `provrace.sh` (about 10 s): the race programs' G sides (tests/race/README.md: trees, nbody, fannkuch, spectral, wordfreq, 1brc, book, json) built with `-P` and run with `GX_POOL_DEBUG` at small sizes, through `tests/compare.sh` with `LANGS="C G"`; each must print what C does, json what its plain build does; not chat. Part of `make check`, in three parts that `make -j` runs side by side (`check-corpus-ports`, `check-corpus-arena`, `check-corpus-prov`) | cc, python3, curl once; cargo; clang or a cc with ASan |
| `check-core-long` | `check-core` at nightly size: 100000 random programs from the day's seeds, every eighth enumerator program emitted as G and checked by gxc (about 4 minutes on 32 cores, the differential test split over the CPUs; `KILL=1` adds the kill table, by hand) | python3 |
| `check-core-pairs` | the model's exhaustive search with two parameters and no rule off (about 8 minutes) | python3 |

`make falseref` is a measurement, not a check
(tests/falseref.sh): generated programs, marked as the messages
ask, that gxc refuses for an escape are run with the escape errors off
under `-P`, AddressSanitizer and ThreadSanitizer, and counted as false
refusals when nothing is found. `tests/frgen.py` writes request-shaped
programs (two distributions); `tools/fuzz.gx` is the third. It fails only
on an accepted program that harms (a hole) or one that doesn't build or
panics by itself. Its sanity check, `sh tests/falseref.sh tests/check`,
finds as clean the three tests `make mutate` calls safe at run time. Needs
clang and python3.

check-chat and check-fanout raise the soft `ulimit -n` to the hard limit
(as Go does for itself) and fail at once, saying how many they need, when
even that is too low (`need_files` in tests/lib.sh). Below it gchat and
gfan ran out of descriptors: 502s, a third of the chat messages, and a
hung gchat -t: `accept()` failed with EMFILE and the accept loop ended.
Since 2026-11-03 accept waits and retries (tests/run/netemfile.gx).
`make nightly` (which always runs `make compare`) and `make compare` (when
it runs chat, the C10k row) make the same check up front, for the largest
need among the server checks they will run (`chat_files`, `fanout_files`, `hostile_files` in
tests/lib.sh), and refuse to start below it rather than fail hours in.

## 7. Performance (pass or fail only in the nightly's compare)

- `make bench` (`ROWS=`, `RUNS=`, `SAVE=`, `BASE=`): timings to compare
  between commits.
- `make irbench` (`SAVE=1`, `LIMIT=`): instructions executed (callgrind) by
  trees, n-body, fannkuch, spectral norm, word counts, 1brc and the order
  book, each in G and in C (tests/compare), and by the order book on maps,
  gscheme on `(fib 20)` and a `!T` of ten words, in G; against
  `tests/irbench.tsv`, and a table of G's instructions over C's, which
  doesn't move with the machine's load (it overstates the gap of programs
  that wait on memory: the book is 2.1 times C's instructions and 1.3
  times its time). Counts, not times, with the maps' hash key fixed
  (`GX_HASH_SEED`), so each program must count the same twice running (it
  stops if not; across runs the counts differ by a few hundred, from paths
  and the environment); fails on a rise of a G row over 2%. The file
  belongs to one compiler and libc: refresh it with `SAVE=1` after changing
  either (needs valgrind). The nightly runs it after `make compare`: it
  fails the night on a G row more than 2% up, keeps the counts in
  `nightly/DATE/irbench.tsv` and appends the table to `compare.md`.
- `make compare` (`BASE="file..."`): the same programs in C, G, Go and Rust,
  with a summary table (needs go and cargo; `ONLY=` picks rows). Rust where a
  program exists (the race pilot's and the corpus's, unreviewed). With BASE
  (earlier `SAVE=` files) it fails if G got more than 30% worse against C
  than their median.
- `tests/specexc.sh [FILE] [-t]`: the exception clauses ("unless",
  "except", "only if", "but not", ...) and restrictions in a spec
  (default docs/SPEC.md), per section. Rules pile up one reasonable
  exception at a time; compare over commits (`git show REV:docs/SPEC.md`).
  2026-11-05: 69 in 1,556 lines, 31 of them in section 9 (memory).

## 8. Switches for debugging and testing

| Switch | Effect |
|---|---|
| `GX_POOL_DEBUG=1` | freed pool memory is poisoned and never reused (use after free shows; with `-P`, stores into it panic) |
| `GX_MAX_MEMORY=n` | panic at the allocating line once arenas would hold more than n bytes |
| `GX_SCHED_SEED=n` | random task schedules, replayable (section 5) |
| `GX_HASH_SEED=n` | the maps' hash key fixed (it is random per process otherwise), so that instruction counts repeat (tests/hashseed.sh, `make irbench`); never for a server: a client who knows the key can choose colliding keys |
| `GX_BORROW_TRAP=1` | the program stops if a map changes while a loop over it reads it in place (a run-time check on exclusivity, SPEC 9.10) |
| `gxc -P` | provenance checks (section 3) |
| `GXC_MUTATE=n\|all` | gxc doesn't report escape error n (section 3) |
| `GXC_MUTATE_MARKS=name\|a,b\|all` | a rule or mechanism of the marks switched off, or several (section 9) |
| `GXC_RESTRICT=1` | `mut` pointer parameters under the marks emitted `restrict`: a measurement only |
| `GXCFLAGS`, `E2E_DIR`, `CC`, `TCC`, `CLANG` | what tests/e2e.sh compiles and builds with |
| `JOBS=n` | how many programs the test scripts run at once (default: one per CPU; `JOBS=1` runs them one by one) |

## 9. The marks and read-only views

The marks (`mut`, `into`, `keep`, `list[T]`) are rules every file is checked
under, and what isn't `mut` is read-only, deeply. What holds them:

- **`make marksmut`** (tests/marksmut.sh): every switch of the marks checker
  (`GXC_MUTATE_MARKS=name`) is caught by a golden (tests/check, tests/run)
  or by a change in what the tree's programs are refused for; it first checks
  that with no switch on nothing counts. In the nightly.
- **`make constfuzz`** (tests/constfuzz.py): nothing is written through a
  read-only view. One graph in which a single slice is shared by every part
  (fields, rows, a `[][]int`, an enum, a map, interfaces held by pointer),
  and 20 to 30 functions given only read-only views of it, each trying one way
  to write (straight writes, `&T` and value methods, bindings in place,
  copies, generics, function and interface values, tasks, channels; a few only
  read). gxc compiles the program, the functions it rejects are dropped and it
  compiles again until it accepts; a trusted dump of the graph before and after
  each kept call must be the same. With the switch `view` off
  (`MUTANT=each`), the functions the real gxc rejected go through the same
  selection and the oracle must see writes (tests/check goldens that change
  are reported but don't count). A run in which gxc keeps no function fails. In `make smoke` (10 seeds) and the
  nightly (10,300 seeds, with the switch).
- **The goldens of the escape rules** (`tests/check/*_fail.gx`,
  tests/marks), each naming its sentence; tests/invariants.sh holds
  INVARIANTS.md to the compiler.
- **tests/dx** (`make check-dx`): programs with the answer a reader of
  CONCEPTS gives, and tests/concepts' quiz (`make check-concepts`).
- **tests/cold** (by hand, models needed): ten small tasks given to a model
  that has read only GUIDE.md; the attempts the marks cost it are the
  measure (README there: results, and what to rerun after the guide or the
  marks change).
- **tools/fuzz.gx** writes marks and lists (its prelude marked, its bodies by
  tests/markup.sh: listadd and `gx fix`); the fuzzers' oracle is the run time
  (ASan, `-P`).

## Not covered yet

Revised 2026-11-27. What is covered stands in the sections above; what is not:

- Metamorphic tests of accepted programs: a `pool {}` or `lift()` added where
  the checker accepts it must not change the output (`check-meta` covers the
  other direction, a refusal that must stay one).
- Clients that read a large response slowly, and many clients each just
  under a limit; a libfuzz target for the HTTP request parser (it reads from
  a net.Conn).
- Runs of hours: a leak of a descriptor or a few bytes per connection in a
  server or the `blocks` pool does not show in 40 minutes.
- Programs the authors did not write: the generators encode what we think G
  programs look like (the gzip and Markdown programs found a compiler bug the
  fuzzers had not); `tests/corpus` ports eight outside programs and the cold
  test (`tests/cold`) is 10 tasks.
- SPEC's examples: only the blocks holding a `fn main(` or marked are
  compiled, the rest can rot.
