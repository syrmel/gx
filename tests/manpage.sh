#!/bin/sh
# docs/gx.1 against the tools it describes: it is valid roff (mandoc, when
# there is one), and every option, subcommand and variable in gxc -h and in
# tools/gx's usage text is in it, so the page can't fall behind them.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: manpage: $*" >&2; exit 1; }
man=docs/gx.1
[ -f "$man" ] || fail "no $man"
gxc=${GXC:-./gxc}
if command -v mandoc > /dev/null; then
	mandoc -Tlint -Wwarning "$man" > "$tmp/lint" 2>&1 || true
	[ ! -s "$tmp/lint" ] || { cat "$tmp/lint" >&2; fail "mandoc -Tlint"; }
else
	echo "manpage: not linted (no mandoc)"
fi
# the page's text as typed: \- is a hyphen, font escapes go
sed -e 's/\\fB//g; s/\\fI//g; s/\\fR//g; s/\\-/-/g' "$man" > "$tmp/flat"

# options: gxc -h, tools/gx's usage block (lines 3-25) and its "#   -x" lines
{
	"$gxc" -h 2>&1 | grep -oE '(^| |\[|\|)--?[A-Za-z]+' | tr -d ' [|'
	sed -n '3,28p' tools/gx | grep -oE '(^| |\[|\|)--?[A-Za-z]+' | tr -d ' [|'
	grep -E '^#   -' tools/gx | grep -oE '^#   --?[A-Za-z]+' | tr -d '# '
} | sort -u > "$tmp/flags"
[ "$(wc -l < "$tmp/flags")" -ge 20 ] || fail "found only $(wc -l < "$tmp/flags") options in the usage texts: has their format changed?"
while read -r f; do
	grep -qE "^\\.B( |.* )$f([^A-Za-z]|\$)" "$tmp/flat" || fail "option $f is not in $man"
done < "$tmp/flags"

# subcommands: gx NAME in the usage block
sed -n '3,28p' tools/gx | grep -oE '^#   +gx [a-z]+|^# usage: gx [a-z]+' | awk '{print $NF}' | grep -v '^gx$' | sort -u > "$tmp/cmds"
echo build >> "$tmp/cmds"
while read -r c; do
	grep -qE "^\\.B gx $c|^\\.BR \"gx \" \\[ $c|gx $c" "$tmp/flat" || fail "subcommand $c is not in $man"
done < "$tmp/cmds"

# variables: tools/gx's env block, and the ones programs read
{
	sed -n '/^# env:/,/^# Libraries/p' tools/gx | grep -oE '\bGX[A-Z_]*[A-Z]\b'
	echo GX_ROOT; echo GX_PATH; echo GX_ABORT; echo GX_MAX_MEMORY; echo GX_STATS
	echo GX_POOL_DEBUG; echo GX_BORROW_TRAP; echo GX_SCHED_SEED; echo GX_BLOCKING_THREADS
	echo CC; echo CFLAGS; echo LDLIBS
} | sort -u > "$tmp/vars"
while read -r v; do
	grep -qE "^\\.B $v\$" "$man" || fail "variable $v is not in $man"
done < "$tmp/vars"

# every GX_ variable the compiler and runtime read is a known one
grep -rhoE 'getenv\("GX[A-Z_]*"\)' src/main.c src/runtime lib | sed 's/getenv("//; s/")//' | sort -u |
	while read -r v; do
		case $v in GX_TEST_VAR) continue ;; esac
		grep -qE "^\\.B $v\$" "$man" || fail "$v is read by the compiler or runtime but not in $man"
	done
# gx help: all of the header on stdout, status 0; a bad command: the synopsis on
# stderr, status 2, nothing on stdout
for h in help -h --help; do
	tools/gx $h > "$tmp/help" 2> "$tmp/err" || fail "gx $h: status $?"
	[ ! -s "$tmp/err" ] || fail "gx $h wrote to stderr"
	grep -q '^usage: gx ' "$tmp/help" || fail "gx $h: no usage line"
	grep -q '^# env:\|^env: ' "$tmp/help" || fail "gx $h: the env block is missing"
done
st=0; tools/gx > "$tmp/out" 2> "$tmp/err" || st=$?
[ $st -eq 2 ] && [ ! -s "$tmp/out" ] && grep -q '^usage: gx ' "$tmp/err" || fail "gx with no command: want usage on stderr, status 2"
echo "manpage: ok ($(wc -l < "$tmp/flags") options, $(wc -l < "$tmp/cmds") subcommands, $(wc -l < "$tmp/vars") variables)"
