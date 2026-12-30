#!/bin/sh
# make test: the licence files are there and agree. LICENSE is Apache-2.0 with
# the LLVM exception, NOTICE names the holder, the VS Code extension says the
# same licence, and every tracked file that carries a copyright notice of
# someone else is named in THIRD-PARTY.
set -eu
git ls-files > /dev/null 2>&1 || exec sh tests/skip.sh git "licence: no git or no git tree: tracked files not listed"
fail() { echo "FAIL: licence: $*" >&2; exit 1; }
[ -f LICENSE ] && [ -f NOTICE ] && [ -f THIRD-PARTY ] && [ -f RUNTIME-EXCEPTION ] || fail "run from the repo root; LICENSE, NOTICE, RUNTIME-EXCEPTION and THIRD-PARTY must exist"
grep -q '^ *Apache License$' LICENSE || fail "LICENSE is not the Apache License"
grep -q 'Version 2.0, January 2004' LICENSE || fail "LICENSE is not version 2.0"
grep -q '^---- LLVM Exceptions to the Apache 2.0 License ----$' LICENSE || fail "LICENSE lacks the LLVM exception"
grep -q '^Copyright 20[0-9][0-9] Preston Meyer AG$' NOTICE || fail "NOTICE lacks the copyright line"
grep -q 'RUNTIME-EXCEPTION' NOTICE || fail "NOTICE does not point to RUNTIME-EXCEPTION"
grep -q '"license": "Apache-2.0 WITH LLVM-exception"' editors/vscode/package.json || fail "editors/vscode/package.json names another licence"
git ls-files | grep -v -E '^(LICENSE|NOTICE|THIRD-PARTY|tests/|docs/|editors/vscode/package-lock\.json)' | while read -r f; do
	[ -f "$f" ] || continue
	grep -Iq -E 'Copyright|SPDX-License' "$f" 2> /dev/null || continue
	grep -q -F "$f" THIRD-PARTY || echo "$f"
done > "${TMPDIR:-/tmp}/licence.$$"
if [ -s "${TMPDIR:-/tmp}/licence.$$" ]; then
	echo "FAIL: licence: carries a copyright notice but is not in THIRD-PARTY:" >&2
	cat "${TMPDIR:-/tmp}/licence.$$" >&2
	rm -f "${TMPDIR:-/tmp}/licence.$$"
	exit 1
fi
rm -f "${TMPDIR:-/tmp}/licence.$$"
# the C of a program with msun code keeps Sun's notice, with the entity table
# WHATWG's, and no other C has either
if [ -x ./gxc ]; then
	t=$(mktemp -d)
	trap 'rm -rf "$t"' EXIT
	printf 'import "lib/math.gx"\nfn main() {\n\tprintln(math.sin(1.0))\n}\n' > "$t/m.gx"
	printf 'fn main() {\n\tprintln(1)\n}\n' > "$t/n.gx"
	GX_ROOT=$(pwd) ./gxc "$t/m.gx" > "$t/m.c" || fail "a program importing lib/math.gx doesn't compile"
	GX_ROOT=$(pwd) ./gxc "$t/n.gx" > "$t/n.c" || fail "a program without imports doesn't compile"
	grep -q 'Copyright (C) 1993 by Sun Microsystems' "$t/m.c" || fail "the C of a program importing lib/math.gx lacks Sun's notice"
	if grep -q 'Sun Microsystems' "$t/n.c"; then fail "the C of a program without msun code carries Sun's notice"; fi
	# through markdown_inline, which imports the table
	printf 'import "lib/markdown_inline.gx"\nfn main() {\n}\n' > "$t/w.gx"
	GX_ROOT=$(pwd) ./gxc "$t/w.gx" > "$t/w.c" || fail "a program importing lib/markdown_inline.gx doesn't compile"
	grep -q 'Copyright © WHATWG' "$t/w.c" || fail "the C of a program with the entity table lacks WHATWG's notice"
	if grep -q 'WHATWG' "$t/n.c"; then fail "the C of a program without the entity table carries WHATWG's notice"; fi
	echo "licence: ok"
else
	sh tests/skip.sh gxc "licence: the notice in the C is not checked (no ./gxc built)" || exit 1
	echo "licence: ok"
fi
