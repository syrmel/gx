# outyet (golang/example outyet/main.go, 129 lines of Go, 232 of G without comments)

The corpus's one service: an HTTP server saying whether a Go version has been
tagged, a poller that asks the repository with `HEAD` until it has, four
exported counters, an HTML template. Ported naively in the original's order
(`outyet/outyet.gx`): `Server`, `poll` as a task, `is_tagged`, the handler.
One thread and no lock where the original has an `RWMutex` and a second
goroutine.

## Predictions (2026-11-25, written before any code of either port)

| Predicted | Found |
|---|---|
| G: 3 to 8 marks, 0 `lift` | right: 6, 0 |
| 0 lines restructured for the checker | **wrong**: 7 (below) |
| no false refusal around the state the poller and handler share | right: both refusals there were correct |
| Rust: 3 to 10 annotations under the old rule | right: 4 |
| row 4: a tie or a small win | **a loss under the old rule** (6 against 4), fewer but not half under the new (6 against 9) |
| G memory below Go's and flat | right: 2.6 MB, flat over 5 million requests |
| one-core throughput between Go's and Rust's | right at 500,000 requests; in one run of 5 million G was ahead of both |
| gaps: TLS, templates, `expvar`, durations, single-dash flags | all, and more (below) |

## Oracle

`sh tests/corpus/outyet.sh`: the original built by `go` from the fetched
source, with one change (`gooutyet.sh`: its base URL, a constant, is a flag
`-url`, as in the ports), and both ports, each through 83 scenarios per seed
(`ref/outyet_check.py`, two seeds): the original's two tests (404 is "No.",
200 is "YES!", the poller stops), a chain of 301, 302, 303, 307 and 308, a
redirect loop and its limit of 10, failing polls (refused, not HTTP, another
scheme), `HEAD`, `POST`, other paths, several requests on a connection, and
generated `-version` strings for the page's escaping. Compared: status,
`Content-Type`, page bytes, upstream requests, the four counters. Not
compared: error texts (only empty or not), Go's `cmdline` and `memstats`, and
the percent-encoding of the upstream path (compared decoded). The original's own
tests pass. Five mutants of the G port were each caught.

## Refusals, in order

| # | Where | Code | Fix | Kind |
|---|---|---|---|---|
| 1 | `App{server: &server, vars: &vars}`: pointers to locals in a struct | E2010 | `server` and `vars` made with `&T{}`, as the message says (5 lines) | restructuring, **correct** (the struct could outlive them) |
| 2 | the poller keeps the error's message in `Vars`, from inside the loop's pool | E2026, then E2011 after `gx fix` wrote `into` | `poll_error` is a `cell[string]` (2 lines of use, 1 of type); no `into`, no `keep` | restructuring, **correct** (the message would dangle) |

Refusal 2 is the one the port was for: state that outlives a request, filled
from inside the request. The first message names marks; `gx fix` wrote them and
then reported that "these errors aren't missing marks", and the second names the
cell. The same road as inih's (`LOG-inih.md`), shorter.

Part of refusal 1 is the port's own doing: the original already holds its
`Server` by pointer, and the G port first made both structs values.

## Library gaps

- No TLS: the original polls an `https://` URL; all three ports here do plain
  HTTP.
- **`lib/http`'s client sends CR and LF in a path or host as given**:
  `-version` with `\r\n` in it adds headers to the poll (shown with a listener;
  the Rust port's own client does the same). Go refuses the URL. A bug, fixed
  in 0.38.0: the G client now fails with `Invalid`.
- The client doesn't percent-encode a path, parse a URL or follow redirects.
- `http.listen` takes every address: `-http localhost:8080` listens on all of
  them, where the original listens on the loopback only.
- No templates (so no contextual escaping: the port has the two escapers this
  page needs), no `expvar`, no durations, no single-dash long flags.

## Counts (`tests/race/count.sh`'s rule)

| | lines | annotations | of them |
|---|---:|---:|---|
| G | 232 | 6 (2.6%) | 6 `mut` |
| Rust | 286 | 9 (3.1%) | 3 lifetimes, 1 `&mut`, 5 between threads (`Mutex<`, `RwLock<`, atomics) |

0 `lift`, 7 lines restructured. Row 1 (marks and restructured lines): 13 of 232
lines, 5.6%, amber.

**The verdict depends on a rule added for this program.** `count.sh` counted
`Rc`, `RefCell` and `Cell` and not their counterparts between threads; they were
added today (decided in the plan before either port, written into the README
after the Rust was written). Without them Rust has 4 and G loses; with them G
has fewer, not half. No earlier row has any, so none moved.

## Rust (2026-11-25, provisional: not reviewed)

`rust/src/outyet.rs` and `bin/outyet.rs`, std only, a thread per connection.
Its HTTP server and client are `outyet_http.rs`, counted on neither side as
`lib/http` is. A Rust programmer would use a crate for this; the corpus allows
none, so the HTTP is a model's, and rows 4 and 5 for this program rest on it.

## Speed and memory (`make compare ONLY=outyet`, best of 5, 500,000 requests, 64 connections, a poll every millisecond)

| | G | Go | Rust |
|---|---:|---:|---:|
| all 32 cores (G has one thread) | 1.73 s | 1.97 s | 0.64 s |
| held to one core | 1.76 s | 2.65 s | 1.58 s |
| p99, one core | 0.3 ms | 0.8 ms | 0.4 ms |
| peak memory, one core | 2.6 MB | 15 MB | 11 MB |

One run of 5,000,000 requests: memory after a tenth and at the end 2588 and
2588 kB (G), 16316 and 16216 (Go), 11444 and 11516 (Rust), one core. Time there:
G 17.7 s, Rust 24.6, Go 26.5; Rust's is far from ten times its short run's, so
treat the one-core times as within noise of each other until repeated.

This measures each side's HTTP library more than the port. The G port uses one
core; serving on more (`parallel` and `listen_shared`) would need the counters
and the poller's answer shared between threads, which was not written.
