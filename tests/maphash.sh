#!/bin/sh
# make check-maphash: the adaptive map hash (#maphash adaptive, the default).
# N int keys chosen (tests/maphash/gen.py, with GX_HASH_SEED known) to share
# one index slot under the fast hash: the default build switches the map to
# SipHash (GX_STATS says so) and answers as the sip build does; the fast
# build never switches and answers the same; ordinary keys never switch.
# Needs python3.
set -eu
command -v python3 > /dev/null || { echo "check-maphash: needs python3" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
seed=12345
n=${N:-6000}
fail() { echo "FAIL: check-maphash: $*" >&2; exit 1; }
python3 -I tests/maphash/gen.py $seed "$n" > "$tmp/attack.gx"
{ echo '#maphash sip'; cat "$tmp/attack.gx"; } > "$tmp/sip.gx"
{ echo '#maphash fast'; cat "$tmp/attack.gx"; } > "$tmp/fast.gx"
for v in attack sip fast; do
	sh tools/gx -o "$tmp/$v" "$tmp/$v.gx"
	GX_HASH_SEED=$seed GX_STATS=1 "$tmp/$v" > "$tmp/$v.out" 2> "$tmp/$v.err" || fail "$v: $(cat "$tmp/$v.err")"
done
want="$((n - n / 2)) $n $((n / 2))"
for v in attack sip fast; do
	[ "$(cat "$tmp/$v.out")" = "$want" ] || fail "$v printed '$(cat "$tmp/$v.out")', wanted '$want'"
done
grep -q '1 maps switched to SipHash' "$tmp/attack.err" || fail "the attack did not switch the map: $(cat "$tmp/attack.err")"
for v in sip fast; do
	grep -q '^gx: memory: peak' "$tmp/$v.err" || fail "#maphash $v: no GX_STATS line, so \"never switched\" says nothing: $(cat "$tmp/$v.err")"
	! grep -q 'switched' "$tmp/$v.err" || fail "#maphash $v switched"
done
# honest keys: sequential and strided ints, and strings, never switch
cat > "$tmp/honest.gx" <<'EOG'
fn main() {
	mut a := map[int]int{}
	mut b := map[string]int{}
	for i in 0..300000 {
		a[i * 4096] = i
	}
	for i in 0..100000 {
		pool {
			b["key-${i}"] = i
		}
	}
	println("${a.len} ${b.len}")
}
EOG
sh tools/gx -o "$tmp/honest" "$tmp/honest.gx"
GX_STATS=1 "$tmp/honest" > "$tmp/honest.out" 2> "$tmp/honest.err" || fail "honest: $(cat "$tmp/honest.err")"
[ "$(cat "$tmp/honest.out")" = "300000 100000" ] || fail "honest printed '$(cat "$tmp/honest.out")'"
grep -q '^gx: memory: peak' "$tmp/honest.err" || fail "honest: no GX_STATS line, so \"never switched\" says nothing: $(cat "$tmp/honest.err")"
! grep -q 'switched' "$tmp/honest.err" || fail "honest keys switched a map: $(cat "$tmp/honest.err")"
echo "check-maphash: $n colliding keys switch the default map once, answers match sip and fast; honest keys never switch"
