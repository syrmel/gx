# G documentation

Pick by what you want to do.

| I want to | Read |
|---|---|
| decide whether G is worth a look | the [top README](../README.md), then [CONCEPTS.md](CONCEPTS.md) |
| learn G | [CONCEPTS.md](CONCEPTS.md) (the ideas, an hour), then [GUIDE.md](GUIDE.md) in four levels, each usable on its own: 1 write a program, 2 own your memory, 3 reach out (C, threads), 4 serve (tasks, HTTP). Its programs are compiled by `make test` |
| look something up | [SPEC.md](SPEC.md): the language as it is; [GRAMMAR.md](GRAMMAR.md): its grammar, checked against the parser both ways |
| see real programs | `../examples/` and `../coreutils/` (the guide's last section says which to read first) |
| work on G itself | [project/](project/): the notes below |

## Where each fact lives

Each fact has one home; the other documents explain at their own level and
link to it instead of restating the details. When two disagree, the home is
right.

| Fact | Home |
|---|---|
| the language: syntax, types, the memory and escape rules, concurrency, the C boundary | [SPEC.md](SPEC.md) |
| the grammar: every production, the parser function that implements it, which are inside the formal core; written as `tools/grammar.ebnf`, rendered by `tools/grammar.sh` | [GRAMMAR.md](GRAMMAR.md) (generated; `tests/grammar.sh` checks it against `gxc -p` both ways) |
| the commands: every `gxc` mode, every `gx` subcommand and option, the environment variables, exit statuses | [gx.1](gx.1) (`man gx`; `tests/manpage.sh` checks it against the tools) |
| every error and warning gxc prints, with its code and an example, and for some codes so far why and the fix (written by `tools/errcat.py`, then edited by hand; gxc prints each code at the end of its line; `gx explain CODE` shows the entry) | [ERRORS.md](ERRORS.md) |
| the idioms: how G code is written | GUIDE, [Idioms](GUIDE.md#idioms) |
| the library modules, their functions and whether each is stable or experimental | SPEC section 13 (the built-ins: section 10) |
| the licence, and the code from other projects | [LICENSE](../LICENSE), [NOTICE](../NOTICE), [RUNTIME-EXCEPTION](../RUNTIME-EXCEPTION), [THIRD-PARTY](../THIRD-PARTY) |
| why the escape rules are enough | [project/INVARIANTS.md](project/INVARIANTS.md) |
| every test and check, and the `make` targets | [project/TESTING.md](project/TESTING.md) |
| how to update a program across a breaking change | [project/CHANGES.md](project/CHANGES.md) |
| the holes found in the checker | [project/REVIEW-ASK.md](project/REVIEW-ASK.md), section 6 |
| test-only environment variables (`GXC_MUTATE*`, `GXC_RESTRICT`) | [project/TESTING.md](project/TESTING.md) |
| the current version | `gxc -V` |

[CONCEPTS.md](CONCEPTS.md) and [GUIDE.md](GUIDE.md) teach; they are not
normative.

Tasks, channels, `select`, timeouts and signals are for servers. A program
that doesn't use them never meets them: start without, add them when you
need them (GUIDE Level 4, SPEC section 12).

## For people working on G (`project/`)

Working notes, apart from the review request: detailed, unedited, and to be
cleaned up after the first release.

| | |
|---|---|
| [CHANGES.md](project/CHANGES.md) | the changes that break programs and what to change in a program (made by `tools/changes.sh`) |
| [CORE.md](project/CORE.md) | a small calculus for the memory rules (judgment J): syntax, homes, typing, the safety theorem; where it is stricter than gxc |
| [TESTING.md](project/TESTING.md) | every test and check, what it catches, how to run it |
| [INVARIANTS.md](project/INVARIANTS.md) | why the escape rules are enough: each rule's invariant, argument and tests, the two judgments (J, K) they follow from, every error classified |
| [REVIEW-ASK.md](project/REVIEW-ASK.md) | what we ask of an adversarial review of the memory-safety claim |
