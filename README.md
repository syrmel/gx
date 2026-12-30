# G

<img src="docs/logo.png" alt="G logo" width="120" align="right">

[![test](https://github.com/syrmel/gx/actions/workflows/test.yml/badge.svg?branch=main)](https://github.com/syrmel/gx/actions/workflows/test.yml)

G is a small experimental programming language intended for developers who
enjoy:

- C's control and simplicity
- V's or Go's modern syntax
- Rust's goal of memory safety without garbage collection

It's called G because it follows the shape of C with some extensions. G's
ambition is to run where C runs (by transpiling to clean and readable C11,
currently tested on Linux with glibc and musl). G programs can include C
headers and call C directly. G aims for memory safety by letting the developer
form an explicit mental model of how memory is used in its arenas, and by
having the compiler reject violations.

The goal of this project was to explore, learn, and share freely what was
learned, especially when it didn't work out as expected. Fast progress came
from the strong use of oracles, a comprehensive approach to testing and
preventing regressions, and ratchets to drive up quality consistently. A
longer article on the lessons learned while building G will follow.

G was my first major effort in LLM-assisted development. I wanted to
stress-test this approach beyond the usual "help me with this Python or shell
or SQL script" by using it for a fairly complex low-level effort. The vast
majority of code and documentation were written using Anthropic's Claude. The
idea for G has been around for a while but it would have taken me a year or
more of dedicated effort to get it to this point without LLM support.

What G needs next is a thorough adversarial review of what it can truly claim
about memory safety. I've tested what I could think of on my own (and what I
could get Claude to try to break), and holes have been found and fixed; now
[more eyeballs are needed](docs/project/REVIEW-ASK.md). Issues, PRs,
questions, and comments are all welcome!

Because "G" is hard to search for and `g` is a common alias for `git`, the
repo, search term, command, and file extension all use `gx` and the compiler
is named `gxc`.

The version is `gxc -V`: before 1.0, a change that breaks programs bumps
the minor number and docs/project/CHANGES.md explains how to update.

## Build

A C11 compiler and POSIX make, on Linux with glibc or musl (Alpine:
`make check-musl` runs the tests there). tcc is optional (fast builds, a
second test compiler).

    make            # ./gxc, the compiler (ISO C11, no dependencies)
    make test       # run after every change
    make check      # run before a commit
    make install    # gxc, gx and the library under PREFIX (/usr/local)

Every `make` target, what it needs and what it catches:
[docs/project/TESTING.md](docs/project/TESTING.md).

## Hello

    fn main() {
    	name := "world"
    	println("hello, ${name}")
    }

    tools/gx run hello.gx          # compile and run (builds are cached)
    tools/gx -o hello hello.gx     # an optimized executable
    tools/gx build -static hello.gx  # one static binary, e.g. for a distroless
                                   # container (docs/GUIDE.md, "Single binaries for containers")
    tools/gx test                  # the tests (test "name" { }) under .

or by hand: `./gxc hello.gx > hello.c && cc -std=c11 -O2 -o hello hello.c`
(line 1 of the C names any libraries to link).

## Where things are

| | |
|---|---|
| [docs/README.md](docs/README.md) | the reading order, by what you want to do |
| [docs/CONCEPTS.md](docs/CONCEPTS.md) | start here: the ideas G is built on, and what they let you predict (an hour's read) |
| [docs/GUIDE.md](docs/GUIDE.md) | tutorial: the language by topic, then worked examples |
| [docs/SPEC.md](docs/SPEC.md) | reference: the language as it is |
| [docs/project/](docs/README.md#for-people-working-on-g-project) | for people working on G: testing, invariants, measurements, reviews |
| `lib/` | library modules written in G (SPEC section 13) |
| `examples/` | programs: a JSON query tool, cron, a key-value server, chat, 1BRC, a Scheme (`gscheme/`), ... |
| `coreutils/` | coreutils and grep in G, checked against GNU |
| `tools/` | `gx`: build, run, test, format, the language server, C bindings (`docs/gx.1`: every command and option) |
| `editors/vscode/` | VS Code extension |

## Licence

Apache License 2.0 with the LLVM exception ([LICENSE](LICENSE)), copyright
Preston Meyer AG ([NOTICE](NOTICE)). With the
[runtime exception](RUNTIME-EXCEPTION), a program built by `gxc`, and the C
`gxc` writes, carry no obligation for G's own runtime and library code in
them. Code from other projects is listed in
[THIRD-PARTY](THIRD-PARTY).
