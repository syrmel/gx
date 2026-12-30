#!/bin/sh
# make check-regex [N=1000] [SEED=1]: lib/regex against libc's regcomp and
# regexec: the same match, start and end, for random patterns in both
# syntaxes, and the same refusals for damaged ones (what each check is: the top of
# tests/regex/diff.py). Needs python3.
set -eu
command -v python3 > /dev/null || { echo "check-regex: needs python3" >&2; exit 1; }
[ "${N:-1000}" -ge 1 ] || { echo "FAIL: check-regex: N=$N: nothing to compare" >&2; exit 1; }
# the oracle is glibc's regexec with REG_STARTEND (text with any byte in it);
# musl has neither, and its engine is not the one to compare with
printf '#include <regex.h>\n#ifndef REG_STARTEND\n#error no REG_STARTEND\n#endif\n' |
	${CC:-cc} -fsyntax-only -x c - 2> /dev/null || {
	exec sh tests/skip.sh glibc "check-regex: this libc has no REG_STARTEND (glibc is the oracle)"
}
[ "$(uname)" != Darwin ] ||
	exec sh tests/skip.sh glibc "check-regex: macOS's regex refuses empty expressions (glibc is the oracle)"
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sh tools/gx -o "$tmp/tool" tests/regex/tool.gx
python3 -I tests/regex/diff.py "${SEED:-1}" "${N:-1000}" "$tmp/tool"
