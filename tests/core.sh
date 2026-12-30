#!/bin/sh
# The executable model of docs/project/CORE.md (tests/core/core.py).
#   make check-core            N=programs (default 5000), FROM=first seed
# 1. tests/core/cases: each program has its expected verdict, and for each
#    rule of the calculus some case must fault (in the model's interpreter)
#    when that rule is switched off: the rule is needed.
# 2. N generated programs: every one the model accepts must run without a
#    fault (a freed object followed, or left in a live one). A fault is a
#    counterexample to the theorem of CORE.md section 4, or to the model.
# 3. a bounded exhaustive search of bodies and call scenarios, with branch coverage;
#    KILL=1 also switches each rule off and says which the search alone kills.
# 4. tests/core/g: the same cases written in G, against gxc (core_g.sh).
# 5. a sample of core programs emitted as G (tests/core/emit.py) and checked by gxc, classified
#    against the model's verdict (tests/core_diff.sh).
# Needs python3 and ./gxc.
set -eu
if ! command -v python3 > /dev/null; then
	exec sh tests/skip.sh python3 'core needs python3'
fi
core="python3 -I tests/core/core.py"
# 0. what the core can't express (tests/core/cover.py, make core-cover): it
#    knows every construct of the tree's programs, and its answers on
#    tests/core/cover.gx stand
python3 -I tests/core/cover.py --check lib/*.gx tests/run/*.gx tests/corpus/*.gx tests/corpus/*/*.gx \
	examples/*.gx examples/*/*.gx coreutils/*.gx tests/book/*.gx tools/*.gx tests/core/cover.gx
python3 -I tests/core/cover.py -v tests/core/cover.gx | grep '^tests/core/cover.gx:' | diff tests/core/cover.expected - ||
	{ echo 'FAIL: core: cover.py answers differently on tests/core/cover.gx (above)' >&2; exit 1; }
$core cases
$core fuzz --n "${N:-5000}" --from "${FROM:-1}"
# 3. the bounded exhaustive search (ENUM= changes its size; KILL=1 adds the kill table)
out=$($core enum ${ENUM:---arity 1 --b1 2 --per-sig 1} --cov) || { echo "$out"; exit 1; }
echo "$out" | sed -n '1p;/NEVER REACHED/p'
if [ "${KILL:-0}" = 1 ]; then
	# every rule off in turn
	$core enum --kill-table --arity 1 --b1 2 --per-sig 1
fi
# 4. the cases in G (tests/core_g.sh): what gxc says of them
sh tests/core_g.sh
# 5. the checker against gxc on emitted programs (tests/core_diff.sh)
sh tests/core_diff.sh
