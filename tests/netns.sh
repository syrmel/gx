#!/bin/sh
# netns.sh CMD [ARG...]: CMD in the network namespace this runs in, with its
# loopback up (unshare -rn sh tests/netns.sh CMD: a namespace of its own)
set -eu
[ $# -gt 0 ] || { echo "netns.sh: no command given" >&2; exit 2; }
ip link set lo up
exec "$@"
