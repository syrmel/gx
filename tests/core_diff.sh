#!/bin/sh
# make check-core, last step: the model's checker against gxc on the same programs (tests/core/diff.py).
# Core programs are emitted as G (tests/core/emit.py); a fixed sample of the enumerator and the hand
# cases are checked by gxc and classified. Fails on a class not in tests/core/diff.expected, and on a
# program gxc accepts that the model refuses and that then does harm (-P, AddressSanitizer).
#   EVERY=K (default 600: 1 program in K of the enumerator)  DIFFN=max programs (default 3000)
#   VEVERY=K (default 200: 1 reassignment program in K), DAY=n which part
#   SEVERY=K (default 97: 1 string program in K, CORE.md 3.19), DAY=n which part
#   OEVERY=K (default 601: 1 owner program in K, CORE.md 3.20), DAY=n which part
#   DIFFOUT=dir keeps the examples of each class
#   JOBS=n worker processes (default: one per CPU)
set -u
bin=${GXC:-./gxc}
if ! command -v python3 > /dev/null; then exec sh tests/skip.sh python3 'core_diff needs python3'; fi
jobs=${JOBS:-$(nproc 2> /dev/null || echo 1)} # (diff.py splits the programs over this many processes; the report is the same)
d="python3 -I tests/core/diff.py --gxc $bin --expected tests/core/diff.expected --jobs $jobs"
[ -n "${DIFFOUT:-}" ] && d="$d --out $DIFFOUT"
$d --source cases || exit 1
$d --source enum --every "${EVERY:-600}" --n "${DIFFN:-3000}" || exit 1
# reassigned locals (CORE.md 3.18): one part of VEVERY, another part each DAY
v=${VEVERY:-200}
$d --source vars --every "$v" --offset $((${DAY:-0} % v)) --n 100000 || exit 1
# strings (CORE.md 3.19), a part the same way
s=${SEVERY:-97}
$d --source str --every "$s" --offset $((${DAY:-0} % s)) --n 100000 || exit 1
# owners (CORE.md 3.20), a part the same way
o=${OEVERY:-601}
$d --source owners --every "$o" --offset $((${DAY:-0} % o)) --n 100000 || exit 1
echo 'core_diff: ok'
