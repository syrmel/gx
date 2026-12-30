#!/bin/sh
# The programs of tests/core/g: the cases of tests/core/cases written in G
# (by hand: G differs from the core, see the header of each), and what gxc
# says of them. "// expect: ok" builds, runs and matches NAME.out;
# "// expect: refused EXXXX" must be refused with that code first. For a
# refusal by an escape rule, gxc with every escape error off (GXC_MUTATE=all)
# must accept it and the run must then be caught by -P (with
# GX_POOL_DEBUG=1): the model says these programs are unsafe, and this is
# where G itself shows it. One caught only by a sanitizer, or running clean
# (the checker is then stricter than the harm), must be listed in
# tests/core_g.expected with that verdict; an unlisted one fails, and so does
# an entry that no longer holds. Without clang, listed sanitizer verdicts are
# SKIPPED. One still refused with escape errors off has the verdict "refused"
# and is listed too.
set -u
expected=tests/core_g.expected
[ -f $expected ] || { echo "FAIL: core_g: no $expected" >&2; exit 1; }
bin=${GXC:-./gxc}
clang=$(command -v clang || true)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail=0 judged=0 byp=0 unrun=0
: > "$tmp/seen"
for src in tests/core/g/*.gx; do
	b=$(basename "$src" .gx)
	want=$(sed -n 's|^// expect: ||p' "$src" | head -1)
	case $want in
	ok)
		"$bin" "$src" > "$tmp/p.c" 2> "$tmp/err" || { echo "FAIL: $b: refused: $(head -1 "$tmp/err")"; fail=1; continue; }
		cc -std=c11 -w -o "$tmp/p" "$tmp/p.c" -lm -lpthread || { echo "FAIL: $b: does not build"; fail=1; continue; }
		"$tmp/p" > "$tmp/out" 2> /dev/null
		cmp -s "$tmp/out" "tests/core/g/$b.out" && echo "ok      $b" || { echo "FAIL: $b: output differs"; fail=1; }
		;;
	refused*)
		code=${want#refused }
		got=$("$bin" "$src" 2>&1 > /dev/null | grep -oE '\[E[0-9]+\]' | head -1 | tr -d '[]')
		if [ "$got" != "$code" ]; then echo "FAIL: $b: gxc says '$got', expected $code"; fail=1; continue; fi
		# only an escape rule (E20xx) has a harm to show at run time
		case $code in E20*) ;; *) echo "refused $b $code (not an escape rule)"; continue ;; esac
		caught=
		still=
		GXC_MUTATE=all "$bin" -P "$src" > "$tmp/p.c" 2> /dev/null || still=1 # refused by a rule this switch does not cover (a mark rule): verdict "refused", listed
		if [ -n "$still" ]; then
			caught=refused
			unrun=$((unrun + 1))
		elif cc -std=c11 -w -o "$tmp/p" "$tmp/p.c" -lm -lpthread 2> /dev/null; then
			GX_POOL_DEBUG=1 timeout 10 "$tmp/p" > /dev/null 2> "$tmp/e" < /dev/null
			grep -q ': panic: provenance: ' "$tmp/e" && caught=-P
		fi
		if [ -z "$caught" ] && [ -n "$clang" ] &&
			clang -std=c11 -w -g -fsanitize=address -o "$tmp/pa" "$tmp/p.c" -lm -lpthread 2> /dev/null; then
			# AddressSanitizer's own report, not any failure (a timeout or a plain exit 1 is not a catch)
			timeout 10 "$tmp/pa" > /dev/null 2> "$tmp/e" < /dev/null
			grep -q 'ERROR: AddressSanitizer' "$tmp/e" && caught=asan
		fi
		if [ -z "$caught" ] && [ -n "$clang" ] && grep -q 'parallel(' "$src"; then # workers on threads: a race
			GXC_MUTATE=all "$bin" "$src" > "$tmp/pt.c" 2> /dev/null &&
				clang -std=c11 -w -g -fsanitize=thread -pthread -o "$tmp/pt" "$tmp/pt.c" -lm 2> /dev/null &&
				timeout 20 "$tmp/pt" > /dev/null 2> "$tmp/e" < /dev/null
			grep -q 'WARNING: ThreadSanitizer' "$tmp/e" 2> /dev/null && caught=tsan
		fi
		got=${caught:-clean}
		echo "refused $b $code (escape off: $got)"
		judged=$((judged + 1))
		echo "$b" >> "$tmp/seen"
		want=$(awk -v n="$b" '$1 == n { print $2 }' $expected)
		if [ "$got" = -P ]; then
			byp=$((byp + 1))
			[ -z "$want" ] || { echo "FAIL: $b: -P catches it now, remove from $expected"; fail=1; }
		elif [ -z "$clang" ] && { [ "$want" = asan ] || [ "$want" = tsan ]; }; then
			sh tests/skip.sh clang "$b: its $want verdict" || fail=1
		elif [ "$got" != "$want" ]; then
			echo "FAIL: $b: $got, and $expected says '${want:-caught by -P}'"
			fail=1
		fi
		;;
	*) echo "FAIL: $b: no '// expect:' line"; fail=1 ;;
	esac
done
for n in $(sed -n 's/^\([a-z0-9_]*\) .*/\1/p' $expected); do
	grep -qx "$n" "$tmp/seen" || { echo "FAIL: $n: listed in $expected, and not judged"; fail=1; }
done
[ "$byp" -gt 0 ] || { echo "FAIL: core_g: -P caught none of $judged refused cases"; fail=1; }
[ $fail = 0 ] && echo "core_g: ok ($((judged - unrun)) refused cases run with escape errors off, $byp caught by -P; $unrun still refused, no harm run)"
exit $fail
