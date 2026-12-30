#!/bin/sh
# cores-stress.sh [RUNS] [JOBS]: tests/run/cores.gx RUNS times (default 10000),
# JOBS at a time (default 4), each killed after 20 s, twice: in this
# network namespace, then in one of its own (unshare -rn, where user
# namespaces are allowed). Prints how many hung or failed each time, with
# the kernel's counters around each pass: SYN retransmits and listen drops
# (/proc/net/netstat) and connection tracking's (/proc/net/stat/nf_conntrack:
# invalid, drop, insert_failed). The cores.gx stall: a
# client's SYN goes unanswered because the namespace's connection-tracking
# table is full (nf_conntrack_count at nf_conntrack_max in
# /proc/sys/net/netfilter), never in a fresh namespace. Run it as a normal
# user.
set -eu
inside=0
if [ "${1:-}" = --inside ]; then # the second pass, run again by unshare
	inside=1 runs=$2 jobs=$3 tmp=$4
else
	runs=${1:-10000}
	jobs=${2:-4}
fi

# counters: a line of NAME=VALUE for what this namespace's kernel says
counters() {
	awk '/^TcpExt:/ { if (!h) { split($0, k); h = 1 } else for (i = 2; i <= NF; i++) v[k[i]] = $i }
		END { printf "TCPSynRetrans=%s ListenDrops=%s ListenOverflows=%s", v["TCPSynRetrans"], v["ListenDrops"], v["ListenOverflows"] }' /proc/net/netstat
	if [ -r /proc/net/stat/nf_conntrack ]; then
		# per CPU, in hex: summed
		awk 'NR == 1 { for (i = 1; i <= NF; i++) k[i] = $i; next }
			{ for (i = 1; i <= NF; i++) s[k[i]] += sprintf("%d", "0x" $i) }
			END { printf " conntrack: invalid=%d drop=%d insert_failed=%d", s["invalid"], s["drop"], s["insert_failed"] }' /proc/net/stat/nf_conntrack
	else
		printf " conntrack: not loaded"
	fi
	echo
}

# pass LABEL: the runs here, with the counters before and after
pass() {
	echo "== $1"
	echo "before: $(counters)"
	bad=$(seq "$runs" | xargs -P "$jobs" -I{} sh -c '
		out=$(timeout -s KILL 20 "$1" 2>&1) && st=0 || st=$?
		[ "$st" = 0 ] && [ "$out" = "$(cat "$2")" ] || echo "st=$st"' _ "$tmp/cores" "$tmp/want" 2> /dev/null | sort | uniq -c)
	echo "after:  $(counters)"
	if [ -z "$bad" ]; then
		echo "0 of $runs runs failed ($jobs at a time)"
	else
		echo "of $runs runs ($jobs at a time):"
		echo "$bad"
	fi
}

if [ $inside = 1 ]; then
	ip link set lo up
	pass "a network namespace of its own"
	exit 0
fi
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
make -s gxc
./gxc tests/run/cores.gx > "$tmp/cores.c" 2> /dev/null
cc -std=c11 -O2 -o "$tmp/cores" "$tmp/cores.c" -lpthread
cp tests/run/cores.out "$tmp/want"
pass "this network namespace"
if unshare -rn true 2> /dev/null; then
	unshare -rn sh "$(pwd)/tests/host/cores-stress.sh" --inside "$runs" "$jobs" "$tmp"
else
	echo "== (no second pass: unshare -rn isn't allowed here)"
fi
