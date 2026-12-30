#!/bin/sh
# tests/specexc.sh [FILE] [-t]: count the exception clauses in a markdown
# spec (default docs/SPEC.md), a measure of rules piling up (TESTING 7).
#   E: exceptions and conditions (unless, except, otherwise, nor, only
#      if/when/where/for/through, but not, other than, "(not", ", not",
#      as long as, provided).
#   R: restrictions (not, no, never, only, can't, isn't, refused, ...).
# Default: per ## section, then TOTAL. -t: one line, "lines E R".
# Not pass or fail: compare over time (git show REV:docs/SPEC.md > f).
set -eu
t=
if [ "${1:-}" = -t ]; then t=-t; shift; fi
f=${1:-docs/SPEC.md}
[ "${2:-}" = -t ] && t=-t
[ -f "$f" ] || { echo "specexc: no file $f" >&2; exit 1; }
awk -v t="$t" '
function cnt(s, re,  c) { c = 0; while (match(s, re)) { c++; s = substr(s, RSTART + RLENGTH) }; return c }
{
	l = " " tolower($0) " "
	gsub(/[`*]/, "", l)
	e = cnt(l, "[^a-z](unless|except|otherwise|nor)[^a-z]") + \
	    cnt(l, "only (if|when|where|for|through)|but not|not when|other than|\\(not |[,;] not |, but |as long as|provided")
	r = cnt(l, "[^a-z](not|no|never|only|can.t|isn.t|aren.t|doesn.t|don.t|won.t|refused|rejected)[^a-z]")
	if ($0 ~ /^## /)
		sec = $0
	E += e; R += r; pe[sec] += e; pr[sec] += r; n[sec]++; lines++
}
END {
	if (t == "-t") { printf "%d %d %d\n", lines, E, R; exit }
	for (s in pe)
		if (s != "")
			printf "%4d E %4d R %4d lines  %s\n", pe[s], pr[s], n[s], s
	printf "%4d E %4d R %4d lines  TOTAL\n", E, R, lines
}' "$f"
