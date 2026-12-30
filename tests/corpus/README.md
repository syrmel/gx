# The corpus

Eight programs written by other people, fixed here **before** any of them is
ported to G, so that what the ports show cannot be explained away by choosing
programs afterwards. The ports are measured against the project's own
yardsticks (does the checker refuse safe programs, how much does a port need
in marks and restructuring, how does it compare with Rust using an arena, how
fast and how big is it); this directory holds the selection, the protocol and
the ports. The originals are not part of this tree: `fetch.sh` fetches them by
pinned commit and checks their sha256.

## Selection criteria (written before the list)

1. Written by someone else, public, with a permissive licence (zlib, MIT,
   BSD, 0BSD). GPL code (busybox, GNU coreutils) is left out on purpose: a
   port is a derivative work and could not sit in this tree under its licence.
2. 79 to 800 lines of code in the file that is ported.
3. Either a parser or a service that builds and drops structures per unit of
   work (the shape the language is aimed at: a daemon, a protocol or format
   parser, a filter), or a named control: a small program where nothing needs a
   lifetime, to see what G adds there, if anything.
4. A deterministic oracle: the original's own tests, or its behaviour on
   generated inputs.
5. No dependency beyond libc and the network.
6. No G port of it exists yet.

## The programs

Pinned in `SOURCES` (kind, name, repo, commit, path, sha256, lines, licence);
`sh tests/corpus/fetch.sh [DIR]` fetches them, `sh tests/corpus/fetch.sh -c
[DIR]` checks.

| # | Program | Origin (commit) | Licence | Lines | Chosen as | Oracle |
|---|---|---|---|---:|---|---|
| 1 | tinyexpr | codeplea/tinyexpr `tinyexpr.c` (ba2e32b) | zlib | 758 | an expression's text becomes a tree of small nodes, evaluated, freed together: the arena shape | `smoke.c` with `minctest.h` |
| 2 | jsmn | zserge/jsmn `jsmn.h` (25647e6) | MIT | 471 | a tokenizer into the caller's array: no pointers to keep alive; the control for "does G add anything where nothing needs a lifetime" | `test/tests.c` |
| 3 | inih | benhoyt/inih `ini.c` (18d8e28) | BSD-3-Clause | 334 | an INI parser with a callback and a line buffer: request-shaped configuration parsing | `tests/`: the `.ini` files and their `baseline_*.txt` |
| 4 | picohttpparser | h2o/picohttpparser `picohttpparser.c` (dd573d8) | MIT or Perl | 715 | an HTTP request, response and header parser that returns slices of the input buffer: the front of a network daemon | `test.c` with `picotest` (h2o/picotest 70b9797) |
| 5 | outyet | golang/example `outyet/main.go` (7f05d21) | BSD-3-Clause | 129 | the one Go **service**: an HTTP server and a polling goroutine with `expvar`. A stretch: its client and templates may need library work, which is recorded as gaps (as coreutils' were) | `outyet/main_test.go` (a fake HTTP server) |
| 6 | paste | landley/toybox `toys/posix/paste.c` (6a0c0ef) | 0BSD | 130 | a small filter, control | the host's `paste` on generated inputs |
| 7 | nl | landley/toybox `toys/posix/nl.c` (6a0c0ef) | 0BSD | 79 | a small filter, control | the host's `nl` |
| 8 | fold | landley/toybox `toys/posix/fold.c` (6a0c0ef) | 0BSD | 97 | a small filter, control | the host's `fold` |

Notes. Toybox's commands use its own framework (`TOY(...)`, `GLOBALS`), so
6 to 8 are ports of the logic and the oracle is a tool, not a test file, for
the options the toybox version implements. toybox has no per-file licence
line; its `LICENSE` (0BSD) applies. Left out on purpose: cJSON (3200 lines),
bc (6000), anything over 800 lines, and the Go programs of the standard
library (they are libraries, not programs).

Port order: nl, fold, paste (quick signal on the controls), then inih, jsmn,
tinyexpr, picohttpparser, outyet last.

## Protocol (every port)

1. **Port naively first**, one function at a time and in the original's
   structure; do not shape the program to please the checker in advance.
2. **Log every refusal** in `LOG-NAME.md`, one line each: the error code or
   rule, what fixed it, and which kind it was: a mark (`mut`, `into`, `keep`),
   a `lift`, a restructuring (a function split, a value moved, a copy added), a
   library gap, or a compiler bug. The log is the data for the
   first kill criterion, I1.
3. **Behaviour must equal the oracle's** before anything is counted.
4. **Counts** (I1): the marks and `lift`s, and the lines
   restructured only for the checker, as a share of the program's lines; with
   `tests/race/count.sh`'s rule, so the Rust side counts lifetimes, `&mut`
   parameters, arena handles and `Rc`/`RefCell`/`Cell`.
5. **Rust** (the annotation counts, and I4): a port of the same behaviour in Rust (`rust/`),
   held to a high bar, checked by the same oracle runs, **reviewed by a Rust
   programmer who did not write it**; until then its figures are
   provisional. Time and peak
   memory against the C or Go original, G and Rust: `make compare`
   (`tests/compare.sh`). The bar:
   - idiomatic, fast Rust as a good Rust programmer would write it: byte
     slices, reused buffers, buffered output; clippy pedantic with nothing
     unexplained;
   - the same algorithm as the original: no optimisation the C and G sides do
     not have;
   - release with fat LTO, one codegen unit, `panic = "abort"`; no
     `target-cpu=native` (C and G get no `-march`);
   - an arena (bumpalo, typed-arena) only where the program has many objects
     freed together: one forced on a filter or a tokenizer would lower the bar
     (tinyexpr will be the first);
   - libc where the original calls libc, through `extern "C"` in one module
     (`rust/src/cffi.rs`), the counterpart of a G port's C block; no crates.
6. **The corpus changes only by a dated entry here with its reason.** Results
   are reported against the corpus as it stood when the first port began.

## Licences of the ports

A port keeps the original's copyright notice and licence in its header, and
gets an entry in `THIRD-PARTY` when it is added. The originals stay outside the
tree.

## Entries

Row numbers in the entries and the logs are those of the first draft of the
kill criteria.

- 2026-11-24: the corpus is fixed as above. No port exists yet.
- 2026-11-24: nl, fold and paste are ported (`nl.gx`, `fold.gx`, `paste.gx`).
  The oracle for each is the original's own logic on stdio (`ref/*_ref.c`),
  not the host's GNU tool, which differs from the original (nl supplies the
  newline a last line lacks, refuses `-w0`, has no `-E`): `make check-corpus`,
  `LOG-nl.md`, `LOG-fold.md`, `LOG-paste.md`. A toybox build as a stronger
  oracle was not run (building a downloaded tarball was refused here).
- 2026-11-25: inih and jsmn are ported (`inih/`, `jsmn/`). Their oracles are
  the originals themselves, built from the fetched sources: inih's 14 own
  baselines plus a differential test over generated INI texts, jsmn a
  differential test over the inputs of its tests and generated texts
  (`inih.sh`, `jsmn.sh`, `LOG-inih.md`, `LOG-jsmn.md`; `ref/ini_dump.c`,
  `ref/jsmn_dump.c`, `ref/inigen.py`, `ref/jsmngen.py`).
- 2026-11-25: Rust ports of nl, fold, paste, inih and jsmn (`rust/`; built by
  `rustlib.sh` into `~/.cache/gx-corpus-rust`), run by the same oracles; step 5
  now names the bar and `make compare` (`tests/race/race.sh` is gone, its rows
  are there). **Provisional: no Rust programmer has reviewed them**, so rows 4
  and 5 do not count yet. Writing a second port found two behaviour
  differences in G's nl (fixed, `LOG-nl.md`), and the first timing run found
  that G's paste held its whole input (a missing `pool`, fixed,
  `LOG-paste.md`).
  An agent's review of the Rust (not a human's) then found that fold, in G and
  in Rust, lost the rest of a line after an overlong UTF-8 sequence, and that
  jsmn's Rust time moves 2.5x with code layout. Both fixes and findings are in
  the logs; the oracles gained the inputs.
- 2026-11-25: tinyexpr is ported, in G (`tinyexpr/`) and Rust (`rust/`, with
  bumpalo, the corpus's first dependency). Its oracle is the original built
  from the fetched source (`ref/te_dump.c`, `ref/tegen.py`, `tinyexpr.sh`;
  its `smoke.c` is the source of the fixed expressions, not run as a program).
  The checker's hardest program so far: `LOG-tinyexpr.md`. The Rust is not
  reviewed, by a person or an agent.
- 2026-11-25: picohttpparser is ported, in G (`picohttpparser/`) and Rust
  (`rust/src/pico.rs`). Its oracle is the original built from the fetched
  source (`ref/pico_dump.c`, `ref/picogen.py`, `picohttpparser.sh`).
  **The first program where G carries more annotations than Rust** (64 against
  52), and past row 5's limits against Rust: `LOG-picohttpparser.md`. The Rust
  is not reviewed, by a person or an agent.
- 2026-11-25: outyet is ported, in G (`outyet/`) and Rust
  (`rust/src/outyet*.rs`): **all eight programs are ported.** Its oracle is the
  original built by go with its base URL made a flag (`gooutyet.sh`,
  `ref/outyet_check.py`, `outyet.sh`); the load client is `outyet/load.go`.
  All three do plain HTTP only. The Rust allows no crate, so its HTTP server and
  client are its own: `LOG-outyet.md`. Not reviewed, by a person or an agent.
- 2026-11-25: no program added. `carena.sh` compares G with C plus one arena,
  the intended user's alternative, on tinyexpr and inih (`carena/`,
  `LOG-carena.md`); it adds a hook, `TE_RELEASE`, to `ref/te_dump.c`, whose
  default is the `te_free` it called before. Run in full 2026-11-26.
- 2026-11-27: no program added. `rarepath.sh` puts four of those slips behind
  guards on rare and error paths (`carena/te_rare.c`, `carena/ini_rare.c`,
  `carena/g/rare/`, `LOG-rarepath.md`). Fuzzed the same day (`make rarepath`):
  libFuzzer found all 16 guarded slips within ten minutes.
- 2026-11-27: **a second set** is fixed, before any of it is ported. The
  eight programs and their figures stand. The second set is reported apart,
  because it was chosen knowing what the ports of the eight showed. It is in
  neither of the kill criteria's sets (corpus, benchmarks).

  Why: none of the eight keeps state that outlives a request and removes it
  piece by piece, and none reads a binary format.

  The criteria are those above, with two changes: Apache-2.0 is a permitted
  licence (criterion 1), and the shapes asked for (criterion 3) are the two
  just named. The lines are `wc -l`, as for the eight.

  | # | Program | Origin (commit) | Licence | Lines | Chosen for | Oracle |
  |---|---|---|---|---:|---|---|
  | 9 | lru | golang/groupcache `lru/lru.go` (2c02b82) | Apache-2.0 | 133 | long-lived state, removed piece by piece | the original, built by `go` with a driver that runs a script of operations |
  | 10 | microtar | rxi/microtar `src/microtar.c` (27076e1) | MIT | 376 | a binary format read and written | the original, built with AddressSanitizer and UBSan, with a driver; generated and damaged archives |

  Port order: lru, then microtar.

  What counts as the same behaviour:
  - lru: the driver's output (results, lengths, evictions in order) over the
    original test's cases and generated scripts. `Clear` calls `OnEvicted`
    in Go's map order, so both sides sort those. Keys and values are strings:
    G's map keys can't be structs, so the original test's struct-key cases
    are dropped and recorded as a language gap. Go's `container/list` is
    part of what is ported; its size is not in the 133 lines, so the share
    row I1 defines is taken over the port's whole file.
  - microtar: the same bytes written, and the same headers, data and error
    codes read. An input on which a sanitizer stops the original is not
    compared: there the port must end with an error, not a panic.

  Also named, not part of the set: toybox `syslogd` (0BSD), which waits for
  UDP and Unix datagrams in `lib/net` and would join by a later entry.
- 2026-11-28: lru is ported, in G (`lru/`) and Rust (`rust/src/lru.rs`). Its
  oracle is the original built by go with a driver (`ref/lru_dump.go`,
  `ref/lrugen.py`, `lru.sh`). One false refusal: `LOG-lru.md`. The Rust is not
  reviewed, by a person or an agent.
- 2026-11-28: microtar is ported, in G (`microtar/`) and Rust
  (`rust/src/microtar.rs`). Its oracle is the original built with
  AddressSanitizer, UBSan and `_FORTIFY_SOURCE=2`, with a driver
  (`ref/microtar_dump.c`, `ref/targen.py`, `microtar.sh`); a sanitizer stopped
  it on about 1 case in 70 of the generated ones. Two of eight predictions were
  wrong (`LOG-microtar.md`). One compiler bug and one false refusal, neither
  fixed. The Rust is not reviewed, by a person or an agent.
