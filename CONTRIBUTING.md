# Contributing

G is under the Apache License 2.0 with the LLVM exception (LICENSE), with an
additional permission for the C that gxc writes (RUNTIME-EXCEPTION). A
contribution you send is under the same terms, both of them. There is no CLA and no
sign-off requirement yet.

Found a safety hole (a program gxc accepts that misuses memory or races)?
Open an issue with the program, the command, what happened and what you
expected; [REVIEW-ASK](docs/project/REVIEW-ASK.md) says more.

Before a change: `make test`; before a commit, `make check`.
CI (`.github/workflows/`) runs `make test` with gcc and with clang and
`make check-musl` on every push and pull request to main; those three must
pass. macOS runs `make test` too, and may fail for now.
What each check covers is in docs/project/TESTING.md. A change to the
language needs a test in tests/, and, if it breaks programs, a line in
docs/project/CHANGES.md saying what to change in a program.
