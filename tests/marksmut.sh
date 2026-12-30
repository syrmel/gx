#!/bin/sh
# make marksmut (TESTING 9): every rule and mechanism of the marks,
# switched off (GXC_MUTATE_MARKS=name, src/check.c mkmuted), is noticed:
# 1. by a golden: a tests/check program's errors change, or a tests/run
#    program no longer passes (tests/e2e.sh; only those gxc says or writes
#    something else of are built and run);
# 2. else by the tree: what its programs and test files refuse changes.
# A switch none notices is a missing test (or a rule that does nothing:
# then it goes). Exits 1 if any. NAMES= picks switches.
# First, with no switch on, every run golden must pass and nothing may count
# as noticed: else every switch would, tested or not.
set -eu
names=${NAMES:-"view listgrow recv recvread arg inplace bind generic exempt use alias callthrough local lwarn fnfit ifacefit varg into intocall intotype intofit intowarn intoro valwarn keep keepcall keeptype keepfit keepwarn sentence excl exclloop exclalias ownval holder ifaceuse rescall retro rolit srccall srctype keepret resuse respath paramref loopro formut derefbase share carrier heldhome fnjoin nowait nowaitfit nowaitcall resregion"}
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "marksmut: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
root=$tmp/g
mkdir "$root"
tar -cf - --exclude=./.git --exclude=./cov --exclude=./nightly --exclude=./fuzz-failures . | tar -xf - -C "$root"
unset GXC_MUTATE_MARKS
# the judges of 2: the tree's programs and test files
judges=$(cd "$root" && grep -l -e '^fn main(' -e '^test "' lib/*.gx tests/run/*.gx tests/run/lib/*.gx tests/prov/*.gx \
	examples/*.gx examples/*/*.gx coreutils/*.gx tests/book/*.gx tools/*.gx 2>/dev/null)
refusals() {
	for j in $judges; do
		a=
		grep -q '^fn main(' "$root/$j" || a=-T
		(cd "$root" && GX_ROOT=$root ./gxc $a "$j" 2>&1 > /dev/null) | grep ': error: ' | sed "s|$root/||"
	done | sort -u
}
refusals > "$tmp/ref0"
# what gxc says and writes of FILE, its exit status included
compiled() {
	st=0
	./gxc "$1" > "$tmp/c" 2> "$tmp/msg" || st=$?
	echo "$st" | cat - "$tmp/msg" "$tmp/c"
}
mkdir "$tmp/base" "$tmp/e2e"
sh tests/e2e.sh > "$tmp/e2e.log" 2>&1 ||
	{ cat "$tmp/e2e.log"; echo "marksmut: FAIL: tests/e2e.sh fails with no switch on" >&2; exit 1; }
for f in tests/run/*.gx; do
	compiled "$f" > "$tmp/base/$(basename "$f" .gx)"
done
goldens=$(ls tests/check/*.gx tests/run/*.gx)
# sets by to what notices the switch that is on ("" for nothing)
notice() {
	by=
	for f in $goldens; do
		case $f in
		tests/run/*)
			n=$(basename "$f" .gx)
			compiled "$f" > "$tmp/new"
			cmp -s "$tmp/new" "$tmp/base/$n" && continue # the same program: it passes
			rm -f "$tmp/e2e/$n.n"
			E2E_TMP=$tmp/e2e E2E_UPDATE=0 GXC=./gxc TCC='' CLANG='' sh tests/e2e.sh --one "$f"
			read -r _ failed < "$tmp/e2e/$n.n" || { echo "marksmut: FAIL: e2e worker died on $f" >&2; exit 1; }
			[ "$failed" = 0 ] || by="golden $f" ;;
		*_fail.gx | *_warn.gx) # their errors or warnings, as tests/run.sh compares them
			./gxc "$f" > /dev/null 2> "$tmp/err" || true # a _fail golden fails
			cmp -s "$tmp/err" "${f%.gx}.err" || by="golden $f" ;;
		*) # a program that passes: its typed AST (.typed), as tests/run.sh's check stage
			if [ -f "${f%.gx}.typed" ]; then
				./gxc -c "$f" > "$tmp/typed" 2> /dev/null || true
				cmp -s "$tmp/typed" "${f%.gx}.typed" || by="golden $f"
			fi ;;
		esac
		[ -z "$by" ] || return 0
	done
	refusals > "$tmp/ref"
	cmp -s "$tmp/ref0" "$tmp/ref" || by="the marked tree's refusals"
}
notice
[ -z "$by" ] || { echo "marksmut: FAIL: noticed with no switch on: $by" >&2; exit 1; }
bad=0
for name in $names; do
	export GXC_MUTATE_MARKS=$name
	notice
	if [ -n "$by" ]; then
		echo "marksmut: $name: caught ($by)"
	else
		echo "marksmut: $name: NOT CAUGHT"
		bad=$((bad + 1))
	fi
done
unset GXC_MUTATE_MARKS
[ "$bad" = 0 ] || { echo "marksmut: FAIL: $bad switch(es) nothing notices"; exit 1; }
echo "marksmut: ok"
