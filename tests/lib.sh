# Sourced by tests/*.sh. Uses and updates $update, $pass, $fail.
check() { # src golden output
	if [ "$update" = 1 ]; then
		printf '%s\n' "$3" > "$2"
		echo "blessed: $2"
	elif [ ! -f "$2" ]; then
		echo "MISSING golden: $2 (run with -u)"
		fail=$((fail + 1))
	elif printf '%s\n' "$3" | diff -u "$2" -; then
		pass=$((pass + 1))
	else
		echo "FAIL: $1"
		fail=$((fail + 1))
	fi
}

# How many programs to run at once: $JOBS, else one per CPU.
njobs() {
	echo "${JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
}

# need_files N WHAT: N open files per process. Raises the soft limit to the
# hard one (as Go does) if N needs it; exits 1 if even that is too low.
need_files() {
	cur=$(ulimit -n)
	if [ "$cur" != unlimited ] && [ "$cur" -lt "$1" ]; then
		ulimit -n "$(ulimit -Hn)" 2> /dev/null || true
		cur=$(ulimit -n)
	fi
	if [ "$cur" != unlimited ] && [ "$cur" -lt "$1" ]; then
		echo "FAIL: $2 needs $1 open files per process; ulimit -n allows $cur (hard $(ulimit -Hn))" >&2
		exit 1
	fi
}

# The open files a process of each server check needs, so that callers
# (nightly, compare) can refuse to start before anything runs.
# chat_files CONNS THREADS: gchat's connections, plus 2 * THREADS^2 pipes
chat_files() { echo $(($1 + 2 * $2 * $2 + 64)); }
# fanout_files CLIENTS: gfan's connection per client and two upstream each
fanout_files() { echo $((3 * $1 + 64)); }
# tests/hostile.py's client: 1,100 connections of its own
hostile_files=1200

# lim CMD [ARG...]: runs CMD for at most $LIMIT seconds (default 60), then
# kills it (SIGKILL: a program stuck in its grace period ends too) and names
# it on stderr. The exit status is CMD's, or 124 when it was killed. Elapsed
# time decides, not the status, which differs between GNU and busybox.
# LIMIT_SCALE (default 1) multiplies it, for emulation (tests/aarch64.sh).
lim() {
	lim_t0=$(date +%s) lim_st=0 lim_max=$((${LIMIT:-60} * ${LIMIT_SCALE:-1}))
	timeout -s KILL "$lim_max" "$@" || lim_st=$?
	if [ "$lim_st" -ne 0 ] && [ $(($(date +%s) - lim_t0)) -ge "$lim_max" ]; then
		echo "TIME LIMIT ($lim_max s) killed: $*" >&2
		return 124
	fi
	return "$lim_st"
}
