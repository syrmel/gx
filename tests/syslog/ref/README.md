# The collector core in Go and Rust

`go/` and `rust/` are the core of `examples/gsyslog` written again, in Go and in
Rust, so that G can be compared with them on something other than a different
program. `make check-syslog-ref` proves they do the same thing; `make
check-syslog-langs` measures what each language costs.

**The core** (identical in the three): UDP, Unix datagram and TCP in; RFC 5424 and
3164 parsed from untrusted bytes, never failing; one line out per message with
control bytes and backslashes escaped; one file out; a queue bounded in messages
(`-q`) and in bytes (`-Q`) that drops what doesn't fit and counts it; `-m` and `-c`
limits; the counters line and its identity; SIGTERM closing the sockets and
draining the queue for up to 5 s; a replay mode (`-F`). Left out of the
references: filters (`-g`, `-x`), rotation, a sink that is opened again after it
failed (they count the failure and drop), `-b` (the receive buffer), `-i`.

**Standard library only.** No crates, no Go modules, no tokio. A real Rust
collector would use tokio and signal-hook, and a real Go one a logging library;
the rule keeps the three on equal footing and the build offline.

**Equivalence is tested, not assumed.** `tests/syslog/refcheck.sh` runs the three
on `sample.log`, on lines made by `gen_lines.py` (the corpus mutated every way it
knows, N lines), on `malformed.txt` over UDP, Unix datagram and TCP, and with
`-m 100`: the output files must be byte for byte the same and so must the
counters. Each reference was broken on purpose once to see the check fail.

## Who wrote what, and what that does to the comparison

All three were written by the same author (Claude, in one session with the
user), and the G program first, over a longer time, with the design changing as
the tests and the benchmark showed things (a byte bound on the queue, a yield in
the receivers, `line_max`). The Go and Rust programs were then written from the
finished G program, in one pass each, each compiling on the first or second
try. So they had the benefit of a design that was already right, and the G
program carries the cost of finding it. Nobody optimised the references after
the comparison and nobody tuned the G program for it. The one-core rows
(`taskset -c 0`, and `GOMAXPROCS=1` for Go) are there because G's scheduler is
one thread and the other two are not; they are the like-for-like rows for CPU.

The G program has features the references lack (see "Left out"); its line count
is shown whole and without the functions that carry them.

## What each language made easy or hard

(Observations while writing.)

- **Go**: the program is the shortest of the three. Goroutines, channels and
  `net` did what was wanted; the one trap was stopping a connection that is
  blocked in a read (`SetReadDeadline` in the past; there is no cancellation of
  a read). The runtime brings its own GC and a few MB of resident memory.
- **Rust**: the parser is the same size as the others; borrowing the input
  (`Entry<'a>`) cost nothing. `std` has no signal handling and no cancellable
  blocking `accept` or `read`, so the program declares `signal(2)` by hand
  (`unsafe`), polls a flag, and gives every socket a 100 ms read timeout. With
  crates (tokio, signal-hook) these disappear, and so would the offline build.
- **G**: the checker refused one design that would have been a use-after-free
  (a buffer made in a pool and kept in a longer-lived struct), which neither
  other language reports; two library gaps (`line_max`, file writes that block
  the thread) and the need for a hand-placed `yield` were found by writing and
  measuring it. G is one scheduler thread: the references use every core unless
  pinned.
