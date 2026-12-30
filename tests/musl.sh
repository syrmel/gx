#!/bin/sh
# make check-musl (needs docker): the tests under musl and BusyBox, and the
# gcron container.
#  1. docker/musl.Dockerfile (Alpine): make test and check-net-valgrind (the
#     datagram tests under valgrind), then make test, check-httpd and
#     check-decimal again with every program linked -static, as a distroless
#     image needs it.
#  2. docker/gcron.Dockerfile: the image gives gcron's expected output, has
#     nothing else in it (no shell), and docker stop ends it at once (PID 1
#     handles SIGTERM) with status 0.
# Not here: check-coreutils compares with GNU coreutils, and Alpine's (built
# for musl, often newer) differs from glibc's in its messages; check-chat
# needs go.
set -eu
command -v docker >/dev/null || {
  echo "check-musl: needs docker" >&2
  exit 1
}
docker version >/dev/null 2>&1 || {
  echo "check-musl: no docker daemon (docker version)" >&2
  exit 1
}
fail() {
  echo "FAIL: check-musl: $*" >&2
  exit 1
}
musl=gx-musl-test
gcron=gx-gcron-test
name=gx-gcron-test-$$
trap 'docker rm -f "$name" > /dev/null 2>&1 || true' EXIT

docker build --network host -q -f docker/musl.Dockerfile -t "$musl" . >/dev/null
# What this image doesn't have is skipped by name (tests/skip.sh): no clang (its sanitizers
# and fuzzers), no AddressSanitizer in gcc, no chez-scheme (gscheme's oracle), and the oracle of check-regex is glibc's.
docker run --rm -e ALLOW_SKIP="clang asan glibc msan chez gzip" "$musl" sh -c '
	set -e
	make test check-net-valgrind
	export LDLIBS=-static CC="cc -static"
	make test check-httpd check-decimal
	# the static build really is: no program interpreter (ld-musl)
	GXC=./gxc sh tools/gx build -o /tmp/gkv examples/gkv.gx
	if readelf -l /tmp/gkv | grep -q INTERP; then
		echo "FAIL: LDLIBS=-static built a dynamic gkv" >&2
		exit 1
	fi
' || fail "tests under musl"
echo "check-musl: tests ok under musl, dynamic and static"

docker build --network host -q -f docker/gcron.Dockerfile -t "$gcron" . >/dev/null
docker run --rm "$gcron" -s 1767225600 -n 151 /etc/gcron/crontab | diff -u examples/crontab.out - ||
  fail "gcron image output"
if docker run --rm --entrypoint /bin/sh "$gcron" -c true >/dev/null 2>&1; then
  fail "gcron image has a shell"
fi
docker run -d --name "$name" "$gcron" >/dev/null
sleep 1
t0=$(date +%s)
docker stop -t 10 "$name" >/dev/null
t=$(($(date +%s) - t0))
[ $t -lt 5 ] || fail "docker stop took ${t}s (SIGTERM ignored as PID 1?)"
st=$(docker inspect -f '{{.State.ExitCode}}' "$name")
[ "$st" = 0 ] || fail "gcron stopped with status $st"
size=$(docker image inspect -f '{{.Size}}' "$gcron")
echo "check-musl: gcron image ok ($((size / 1024)) KB, stopped in ${t}s)"
