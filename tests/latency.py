#!/usr/bin/env python3
"""How late gcron wakes for a second it was due at (make check-latency).

  python3 -I tests/latency.py [-n SECONDS] [-l LIMIT_MS]

Two measurements, run side by side for SECONDS (default 10) each:

  helper  hc_wait_until, cut out of examples/gcron.gx and built with a
          small C driver ($CC, default cc): woken for each of the next
          SECONDS seconds, how far past the second's start it returned.
  gcron   examples/gcron.gx, built with tools/gx ($GXC), on a crontab "* * * * * * tick" (TZ=UTC): for
          each line, how far past its stamped second it reached this end of
          the pipe (wake-up, printing and the pipe together).

Fails when either wakes before its second, when gcron skips or repeats a
second, or when either is ever later than LIMIT_MS (default 50; the wait
itself usually takes well under a millisecond on an idle machine).
"""

import argparse
import calendar
import os
import pathlib
import subprocess
import sys
import tempfile
import threading
import time

root = pathlib.Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument("-n", type=int, default=10)
ap.add_argument("-l", type=float, default=50.0)
opt = ap.parse_args()
if not 1 <= opt.n <= 10000:
    sys.exit("latency: -n must be 1-10000")

# the function exactly as gcron has it, braces balanced
src = (root / "examples/gcron.gx").read_text()
start = src.index("static void hc_wait_until(")
depth, end = 0, None
for i in range(src.index("{", start), len(src)):
    if src[i] == "{":
        depth += 1
    elif src[i] == "}":
        depth -= 1
        if depth == 0:
            end = i + 1
            break
assert end is not None, "hc_wait_until: unbalanced braces"

driver = (
    """#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
"""
    + src[start:end]
    + r"""
int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 1;
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts)) return 3;
    int64_t first = (int64_t)ts.tv_sec + 1;
    for (int i = 0; i < n; i++) {
        int64_t target = first + i;
        hc_wait_until(target);
        if (clock_gettime(CLOCK_REALTIME, &ts)) return 3;
        printf("%lld\n", (long long)(((int64_t)ts.tv_sec - target) * 1000000000LL + ts.tv_nsec));
    }
    return 0;
}
"""
)


def summary(name, ns):
    ns = sorted(ns)
    n = len(ns)
    pick = lambda q: ns[min(n - 1, (q * (n - 1) + 99) // 100)] / 1e6
    print(f"latency: {name}: samples={n} min={ns[0] / 1e6:.3f}ms median={ns[(n - 1) // 2] / 1e6:.3f}ms "
          f"p99={pick(99):.3f}ms max={ns[-1] / 1e6:.3f}ms", flush=True)
    return ns


def run_gcron(tmp, out, errs):
    try:
        run_gcron_(tmp, out, errs)
    except Exception as e:  # a thread's exception would only reach the thread hook: a pass
        errs.append(f"gcron: {type(e).__name__}: {e}")


def run_gcron_(tmp, out, errs):
    tab = pathlib.Path(tmp) / "crontab"
    tab.write_text("* * * * * * tick\n")
    env = dict(os.environ, TZ="UTC")
    # LATENCY_GCRON: a stand-in for the binary (tests/breakchecks.sh)
    exe = os.environ.get("LATENCY_GCRON") or str(pathlib.Path(tmp) / "gcron")
    p = subprocess.Popen([exe, str(tab)], stdout=subprocess.PIPE, bufsize=0, env=env)
    prev = None
    try:
        while len(out) < opt.n:
            line = p.stdout.readline()
            got = time.time_ns()
            if not line:
                errs.append("gcron: output ended")
                return
            stamp, job = line.decode().split(" ", 1)
            due = calendar.timegm(time.strptime(stamp, "%Y-%m-%dT%H:%M:%S"))
            if job != "tick\n" or (prev is not None and due != prev + 1):
                errs.append(f"gcron: after {prev} got {line!r}")
                return
            prev = due
            ns = got - due * 1000000000
            if ns < 0:
                errs.append(f"gcron: {stamp} arrived {-ns} ns early")
                return
            out.append(ns)
    finally:
        p.terminate()
        p.wait()


with tempfile.TemporaryDirectory() as tmp:
    c = pathlib.Path(tmp) / "latency.c"
    exe = pathlib.Path(tmp) / "latency"
    c.write_text(driver)
    cc = os.environ.get("CC", "cc").split()
    subprocess.run([*cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)],
                   check=True)
    subprocess.run(["sh", str(root / "tools/gx"), "-o", str(pathlib.Path(tmp) / "gcron"),
                    str(root / "examples/gcron.gx")], check=True)
    gc, errs = [], []
    t = threading.Thread(target=run_gcron, args=(tmp, gc, errs))
    t.start()
    helper = [int(x) for x in subprocess.run([str(exe), str(opt.n)], check=True,
                                             capture_output=True, text=True).stdout.split()]
    t.join()

if any(x < 0 for x in helper):
    errs.append(f"helper: woke {-min(helper)} ns early")
for name, ns in (("helper", helper), ("gcron", gc)):
    if len(ns) != opt.n:  # both must have been measured, not just not failed
        errs.append(f"{name}: {len(ns)} samples, wanted {opt.n}")
    elif summary(name, ns)[-1] > opt.l * 1e6:
        errs.append(f"{name}: over the {opt.l:g} ms limit")
for e in errs:
    print("FAIL: latency: " + e, file=sys.stderr)
sys.exit(1 if errs else 0)
