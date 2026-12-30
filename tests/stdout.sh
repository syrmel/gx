#!/bin/sh
# #stdout modes and flush(): what a program printed reaches a pipe while the
# program is still blocked on read_line (line, the default, and none), or
# only at exit (full); flush() pushes out a prompt without a newline, in any
# mode. Honours GXC.
set -eu
export GXC=${GXC:-./gxc}
tmp=$(mktemp -d)
# mixed.awk: count the lines that aren't one thread's whole line: "TAG T N"
# and 30 FILLs, or (stdout) 1500 times one digit 0-7
cat > "$tmp/mixed.awk" <<'EOF'
NF == 4 && $1 == tag && $2 ~ /^[0-7]$/ && $3 ~ /^[0-9]+$/ && length($4) == 30 && $4 ~ ("^" fill "+$") { next }
tag == "out" && length($0) == 1500 && $0 ~ /^[0-7]+$/ { t = $0; gsub(substr($0, 1, 1), "", t); if (t == "") next }
{ bad++ }
END { print bad + 0 }
EOF
trap 'rm -rf "$tmp"' EXIT
n=0
run() { # directive body expected-while-blocked
	n=$((n + 1))
	f=$tmp/p$n
	{
		[ -z "$1" ] || echo "$1"
		printf 'import "lib/io.gx"\nfn main() {\n%s\n\tline := io.read_line() or { "" }\n\tprintln("<${line}>")\n}\n' "$2"
	} > "$f.gx"
	sh tools/gx -o "$f" "$f.gx"
	mkfifo "$f.in"
	"$f" < "$f.in" > "$f.out" &
	pid=$!
	exec 3> "$f.in"
	i=0
	while [ "$(cat "$f.out")" != "$3" ] && [ $i -lt 100 ]; do # up to 5 s: other checks may be loading the machine
		sleep 0.05
		i=$((i + 1))
	done
	sleep 0.1 # and nothing more arrives
	got=$(cat "$f.out")
	echo x >&3
	exec 3>&-
	wait "$pid"
	[ "$got" = "$3" ] || { echo "FAIL: '$1' while blocked: '$got', expected '$3'" >&2; exit 1; }
}
run "" '	println("ready")' ready              # the default is line buffering
run "#stdout line" '	println("ready")' ready
run "#stdout none" '	print("rea")
	print("dy")' ready                        # unbuffered: even without a newline
run "#stdout full" '	println("ready")' ""          # buffered until exit
run "" '	print("prompt> ")
	flush() or {}' "prompt> "                      # flush: a prompt without a newline
run "#stdout full" '	println("ready")
	flush() or {}' ready
# println and eprintln from several threads: whole lines, never mixed (short
# lines and ones past the 1 KB stack buffer), in every mode
case ${CC:-cc} in
*tcc*) ;; # no threads
*)
	for mode in "" "#stdout full" "#stdout none"; do
		n=$((n + 1))
		f=$tmp/p$n
		{
			[ -z "$mode" ] || echo "$mode"
			cat <<'HP'
fn work(k int, i int, n int) int {
	long := "z".replace("z", "") + "${i}" // the same text, 1,500 bytes, per thread
	mut b := list[u8]{}
	for _ in 0..1500 {
		b.push(long[0])
	}
	for j in 0..k {
		println("out ${i} ${j} yyyyyyyyyyyyyyyyyyyyyyyyyyyyyy")
		eprintln("err ${i} ${j} xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx")
		if j % 100 == 0 {
			println(string(b))
		}
	}
	return 0
}

fn main() {
	r := parallel(8, bind(work, 3000))
}
HP
		} > "$f.gx"
		sh tools/gx -o "$f" "$f.gx"
		"$f" > "$f.out" 2> "$f.err"
		# awk, not grep: back-references and counts over 255 ({1499}) are not
		# portable regexps (BusyBox rejects them, and || true hid that)
		bad=$(awk -v tag=out -v fill=y -f "$tmp/mixed.awk" "$f.out")
		bad=$((bad + $(awk -v tag=err -v fill=x -f "$tmp/mixed.awk" "$f.err")))
		lines=$(($(wc -l < "$f.out") + $(wc -l < "$f.err")))
		[ "$bad" -eq 0 ] && [ "$lines" -eq $((8 * (3000 + 30 + 3000))) ] ||
			{ echo "FAIL: '$mode': $bad mixed lines of $lines from threads" >&2; exit 1; }
	done ;;
esac
# a failed write: the exit message says what and why as GNU does ("PROG: write
# error: No space left on device"), status 1; flush() hands the first error
# since its last call to the program, and clears it; the exit message stays
if [ -w /dev/full ]; then
	cat > "$tmp/full.gx" <<'EOF'
fn main() int {
	println("hello")
	return 0
}
EOF
	sh tools/gx -o "$tmp/full" "$tmp/full.gx"
	st=0
	"$tmp/full" > /dev/full 2> "$tmp/full.err" || st=$?
	[ "$st" -eq 1 ] || { echo "FAIL: write error: status $st, expected 1" >&2; exit 1; }
	[ "$(cat "$tmp/full.err")" = "full: write error: No space left on device" ] ||
		{ echo "FAIL: write error: message '$(cat "$tmp/full.err")'" >&2; exit 1; }
	cat > "$tmp/seen.gx" <<'EOF'
fn main() int {
	println("hello")
	flush() or e {
		eprintln("flush: ${e.msg}")
		flush() or { return 7 } // cleared: nothing new has failed
		eprintln("second flush ok")
		return 0
	}
	return 0
}
EOF
	sh tools/gx -o "$tmp/seen" "$tmp/seen.gx"
	st=0
	"$tmp/seen" > /dev/full 2> "$tmp/seen.err" || st=$?
	[ "$st" -eq 1 ] || { echo "FAIL: flush error: status $st, expected 1 (the exit message stays)" >&2; exit 1; }
	[ "$(cat "$tmp/seen.err")" = "flush: write error: No space left on device
second flush ok
seen: write error: No space left on device" ] ||
		{ echo "FAIL: flush error: stderr '$(cat "$tmp/seen.err")'" >&2; exit 1; }
fi
echo "stdout: ok"
