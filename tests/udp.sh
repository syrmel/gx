#!/bin/sh
# make check-udp [N=1000000]: lib/net's datagrams under load. tests/udp/blast.gx
# sends N datagrams, from 16 sockets, to 3 sockets that share a port
# (listen_udp_shared, one per thread), a pool per datagram. The run fails if
# fewer than 99% arrive (loopback in a namespace of its own drops almost
# none; the kernel may drop when a receiver falls behind, and the count is
# shown) or if resident memory grew more than 2 MB between a tenth of the way
# and the end, which it would if a datagram's memory outlived its pool.
# tests/udp/v6.gx sends one over ::1 (skipped, cause ipv6, if the namespace has
# no ::1 on lo: /proc/net/if_inet6 says; any failure with one there fails). Runs in a network namespace of its own where unshare allows: a
# loaded loopback in a tracked namespace fills the conntrack table. Needs
# nothing but a C compiler.
set -eu
export GXC=${GXC:-$(pwd)/gxc}
n=${N:-1000000}
[ "$n" -ge 1 ] || { echo "FAIL: check-udp: N=$n: nothing to send" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: check-udp: $*" >&2; exit 1; }
ns=
if command -v unshare > /dev/null && command -v ip > /dev/null &&
	unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
	ns="unshare -rn sh tests/netns.sh"
fi
sh tools/gx -o "$tmp/blast" tests/udp/blast.gx 2> /dev/null || fail "blast did not build"
sh tools/gx -o "$tmp/v6" tests/udp/v6.gx || fail "v6 did not build"

# shellcheck disable=SC2086
timeout 300 $ns "$tmp/blast" "$n" > "$tmp/blast.out" 2>&1 || { cat "$tmp/blast.out" >&2; fail "blast failed"; }
sent=$(sed -n 's/^sent //p' "$tmp/blast.out")
got=$(sed -n 's/^received //p' "$tmp/blast.out")
early=$(sed -n 's/^rss early \([0-9-]*\) late .*/\1/p' "$tmp/blast.out")
late=$(sed -n 's/^rss early [0-9-]* late \([0-9-]*\)/\1/p' "$tmp/blast.out")
{ [ -n "$sent" ] && [ -n "$got" ] && [ -n "$early" ] && [ -n "$late" ]; } || { cat "$tmp/blast.out" >&2; fail "blast printed no counts"; }
[ "$sent" = "$n" ] || fail "sent $sent of $n"
[ "$early" -gt 0 ] && [ "$late" -gt 0 ] || fail "no memory reading (early $early, late $late)"
[ $((got * 100)) -ge $((n * 99)) ] || fail "received $got of $n"
[ $((late - early)) -le 2048 ] || fail "memory grew from $early to $late KB over the run"
echo "check-udp: $got of $n datagrams received by 3 sockets on one port; rss $early -> $late KB"

# does the namespace the program runs in have ::1? (the kernel's own list)
# shellcheck disable=SC2086
if $ns grep -q '^00000000000000000000000000000001 ' /proc/net/if_inet6 2> /dev/null; then
	# shellcheck disable=SC2086
	timeout 60 $ns "$tmp/v6" > "$tmp/v6.out" 2>&1 || { cat "$tmp/v6.out" >&2; fail "the IPv6 test failed"; }
	[ "$(cat "$tmp/v6.out")" = "six from ::1 on port true
back" ] || { cat "$tmp/v6.out" >&2; fail "IPv6 echo is not what it should be"; }
	echo "check-udp: IPv6 echo ok"
else
	sh tests/skip.sh ipv6 "check-udp: no ::1 on loopback here"
fi
