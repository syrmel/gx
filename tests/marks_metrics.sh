#!/bin/sh
# Marks and lift calls per KLOC of code (blank and comment lines excluded).
# usage: tests/marks_metrics.sh [name:file...]   default: coreutils, lib/http.gx
# Parameter marks: mut/into/keep as words in a fn signature (up to the first
# '{'). Local mut: "mut x :=" bindings, counted apart (not an annotation on an
# interface). Heuristic, text-based: strings are blanked first.
set -eu
[ $# -gt 0 ] || set -- coreutils:"$(ls coreutils/*.gx)" http:lib/http.gx
for spec; do
	name=${spec%%:*}; files=${spec#*:}
	# shellcheck disable=SC2086
	cat $files | sed -e 's/"[^"]*"/""/g' -e 's://.*$::' | grep -v '^[[:space:]]*$' >"${TMPDIR:-/tmp}/mm.$$"
	loc=$(wc -l <"${TMPDIR:-/tmp}/mm.$$")
	sig=$(grep -E '^[[:space:]]*(pub[[:space:]]+)?fn[[:space:]]' "${TMPDIR:-/tmp}/mm.$$" | sed 's/{.*//' |
		grep -oE '\b(mut|into|keep)\b' | wc -l)
	loc_mut=$(grep -cE '\bmut[[:space:]]+[A-Za-z_][A-Za-z_0-9]*[[:space:]]*:=' "${TMPDIR:-/tmp}/mm.$$" || true)
	lifts=$(grep -oE '\blift\(' "${TMPDIR:-/tmp}/mm.$$" | wc -l)
	rm -f "${TMPDIR:-/tmp}/mm.$$"
	[ "$loc" -gt 0 ] || { echo "$name: no code" >&2; exit 1; }
	awk -v n="$name" -v l="$loc" -v s="$sig" -v m="$loc_mut" -v f="$lifts" 'BEGIN{
		printf "%-10s %6d lines  param marks %4d (%.1f/KLOC, %.2f%% of lines)  local mut %4d (%.1f/KLOC)  lift %3d (%.2f/KLOC)\n",
		n,l,s,s*1000/l,s*100/l,m,m*1000/l,f,f*1000/l}'
done
