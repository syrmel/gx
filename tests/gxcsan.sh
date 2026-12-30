#!/bin/sh
# tests/gxcsan.sh BINARY NAME (make check-gxc-san, check-gxc-msan): a sanitized
# gxc, ./BINARY, runs the goldens, e2e, -w and effects, then -e and -i over
# every .gx in the tree (the index runs the checker on programs with errors
# too, the paths the goldens reach least). Any sanitizer report fails.
set -eu
bin=./$1 name=$2
[ -x "$bin" ] || { echo "FAIL: $name: no $bin" >&2; exit 1; }
export GXC=$bin
sh tests/run.sh
sh tests/e2e.sh
sh tests/wait.sh
sh tests/effects.sh
err=$1.err
trap 'rm -f "$err"' EXIT
n=0
for f in $(find lib examples tests tools coreutils -name '*.gx' | sort); do
	for m in -e -i; do
		"$bin" $m "$f" > /dev/null 2> "$err" || true
		if grep -q 'Sanitizer\|runtime error' "$err"; then
			cat "$err" >&2
			echo "FAIL: $1 $m $f" >&2
			exit 1
		fi
	done
	n=$((n + 1))
done
echo "$name: ok ($n files under -e and -i)"
