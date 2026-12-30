# The least-surprise suite

Small programs, each with the answer a reader of
[docs/CONCEPTS.md](../../docs/CONCEPTS.md) expects, written into the
program: `// want error` at the end of each line that should be refused,
otherwise `// out: TEXT` lines giving its output; the second line says
in one sentence what the reader expects. They were written under the
marks before today's rules retired;
since 0.20.0 the marks are the rules.

`make check-dx` (tests/dx.sh) compares each with gxc: errors by line
(warnings ignored), the output, and whether any diagnostic says "const"
(never wanted under the marks). Where gxc's answer differs, the program
is listed in `known` with the items that change it; the
summary counts them by item. A difference not listed fails, and so does
a listed program that now passes: take it off the list, so the list only
shrinks. `V=1` prints the known differences.

Adding a program: write what a reader expects, not what gxc does; if it
differs, list it in `known` with its item, or open an issue.
