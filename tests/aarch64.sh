#!/bin/sh
# make check-aarch64 (needs docker, and an arm64 emulator registered with the
# kernel): G's tests on aarch64, under qemu-user, in an arm64 Alpine image
# (docker/musl.Dockerfile). The stack switch (gxr_switch, assembly on
# aarch64), the calling convention and the C really run, slowly. What
# emulation can't show is memory ordering (x86-64 hosts give the stronger
# one), so the threaded runtime still needs hardware.
#
#   TARGETS  make targets to run in the image (default: test)
#   SEEDS    then tests/sched.sh with this many scheduler seeds: tasks
#            switching at random, the stack switch's heaviest user
#            (default 10; 0: skip)
#   SCALE    multiplies every time limit (LIMIT_SCALE; default 10)
#
# Without an emulator this stops at once and says how to get one:
#   docker run --privileged --rm tonistiigi/binfmt --install arm64
# (once per boot; needs binfmt_misc in the kernel), or the distribution's
# qemu-user with its binfmt registration (Void: qemu-user-aarch64).
set -eu
fail() {
  echo "FAIL: check-aarch64: $*" >&2
  exit 1
}
command -v docker >/dev/null || fail "needs docker"
docker version >/dev/null 2>&1 || fail "no docker daemon (docker version)"
plat=linux/arm64
base=$(sed -n 's/^FROM //p' docker/musl.Dockerfile | head -n 1)
arch=$(docker run --rm --platform $plat "$base" uname -m 2>/dev/null) || arch=
[ "$arch" = aarch64 ] || fail "no arm64 emulation: a $plat container did not run (got '${arch:-nothing}').
  Register qemu-user for the kernel, e.g.
    docker run --privileged --rm tonistiigi/binfmt --install arm64
  (needs binfmt_misc: mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc),
  or install the distribution's qemu-user for aarch64 with its binfmt files."

image=gx-aarch64-test
docker build --platform $plat --network host -q -f docker/musl.Dockerfile -t $image . >/dev/null
docker run --rm --platform $plat \
  -e LIMIT_SCALE="${SCALE:-10}" -e SEEDS="${SEEDS:-10}" -e TARGETS="${TARGETS:-test}" \
  $image sh -c '
	set -e
	[ "$(uname -m)" = aarch64 ] || { echo "FAIL: check-aarch64: the image runs as $(uname -m)" >&2; exit 1; }
	# the compiler here targets aarch64: the assembly stack switch is the one built
	cc -dM -E - < /dev/null | grep -q "^#define __aarch64__ 1" ||
		{ echo "FAIL: check-aarch64: cc does not define __aarch64__" >&2; exit 1; }
	make $TARGETS
	if [ "$SEEDS" -gt 0 ]; then sh tests/sched.sh; fi
' || fail "make ${TARGETS:-test} and sched.sh under qemu failed (the output above says where)"
echo "check-aarch64: ok under qemu-user: make ${TARGETS:-test}, sched.sh with ${SEEDS:-10} seeds"
