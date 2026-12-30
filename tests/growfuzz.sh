#!/bin/sh
# make growfuzz [N=1000] [FROM=1]: tests/growfuzz.py programs for seeds
# FROM..FROM+N-1, each run under GX_MAX_MEMORY. A program that passes the
# limit grew, so the growth lint must have warned about it: one that grew
# without a warning is a false negative, kept in fuzz-failures/, and fails
# the run. Warnings on programs that didn't grow are counted, not failures
# (the lint is conservative). Honours GXC and CC.
set -eu
n=${N:-1000}
from=${FROM:-1}
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GX_CACHE="$tmp/cache"
mkdir -p fuzz-failures
cat > "$tmp/one.sh" <<'W'
# one.sh TMP SEED
tmp=$1
d=$tmp/$2
mkdir "$d"
trap 'rm -rf "$d"' EXIT
python3 -I tests/growfuzz.py "$2" > "$d/p.gx"
if ! "$GXC" -c "$d/p.gx" > /dev/null 2> "$d/warn"; then
	cp "$d/p.gx" "fuzz-failures/grow-reject-$2.gx"
	echo "rejected (a generator bug): seed $2: $(head -n 1 "$d/warn")"
	echo bad >> "$tmp/verdicts"
	exit 0
fi
warned=0
grep -q 'warning: this loop' "$d/warn" && warned=1
sh tools/gx -o "$d/p" "$d/p.gx" 2> /dev/null
st=0
GX_MAX_MEMORY=16M timeout 60 "$d/p" > /dev/null 2> "$d/err" || st=$?
grew=0
if grep -q 'memory limit exceeded' "$d/err"; then
	grew=1
elif [ $st -ne 0 ] && [ $st -ne 3 ] && ! grep -q 'panic: stop' "$d/err"; then
	cp "$d/p.gx" "fuzz-failures/grow-run-$2.gx"
	echo "unexpected exit $st: seed $2: $(head -n 1 "$d/err")"
	echo bad >> "$tmp/verdicts"
	exit 0
fi
if [ $grew = 1 ] && [ $warned = 0 ]; then
	cp "$d/p.gx" "fuzz-failures/grow-$2.gx"
	echo "GREW WITHOUT A WARNING: seed $2 (fuzz-failures/grow-$2.gx)"
	echo bad >> "$tmp/verdicts"
else
	echo "grew$grew-warned$warned" >> "$tmp/verdicts"
fi
W
seq "$from" $((from + n - 1)) | xargs -P "$(nproc)" -n 1 sh "$tmp/one.sh" "$tmp"
count() { grep -c "^$1\$" "$tmp/verdicts" || true; }
bad=$(count bad)
echo "growfuzz: $n programs: grew and warned $(count grew1-warned1), neither $(count grew0-warned0)," \
	"warned without growing $(count grew0-warned1), grew without a warning $bad"
[ "$bad" -eq 0 ] || exit 1
total=$(grep -c . "$tmp/verdicts" || true)
[ "$total" -eq "$n" ] || { echo "FAIL: growfuzz: $total verdicts for $n programs: a worker died" >&2; exit 1; }
# if no program ever grew past the memory limit (GX_MAX_MEMORY never fires, or its message changed:
# src/emit.c), "grew without a warning" is 0 for want of looking
if [ "$n" -ge 10 ] && [ "$(count grew1-warned1)" -eq 0 ]; then
	echo "FAIL: growfuzz: none of $n programs grew past the limit and was warned about: the check looked at nothing" >&2
	exit 1
fi
