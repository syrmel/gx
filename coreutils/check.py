#!/usr/bin/env python3
"""Runs the G coreutils against GNU coreutils and compares them.

  python3 -I coreutils/check.py [-b BIN] [-s MB] [UTIL...]

Each case runs both programs in the same fresh directory of input files,
with LC_ALL=C and argv[0] the utility's name; stdout, stderr, the exit
status and any files the case names must be the same. Then, per utility, a
streaming case on a small and a large input (MB, default 64) gives the time
and the peak memory (the process's high-water mark) of both: a peak that
grows with the input is reported as GROWS.
"""
import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time

GNU = "/usr/bin"


def text(rng, lines, width=60):
    words = ["alpha", "beta", "gamma", "delta", "x", "", "  lead", "tab\there", "Zeta", "zeta", "0", "12", "-3"]
    out = []
    for _ in range(lines):
        out.append(" ".join(rng.choice(words) for _ in range(rng.randint(0, width // 6))))
    return ("\n".join(out) + "\n").encode()


def fixtures(rng):
    f = {}
    f["a"] = text(rng, 40)
    f["b"] = text(rng, 25)
    f["empty"] = b""
    f["nonl"] = b"first\nsecond\nno newline"
    f["blank"] = b"\n\n\none\n\n\n\ntwo\n\n"
    f["bin"] = bytes(rng.randrange(256) for _ in range(3000))
    f["long"] = b"x" * 300000 + b"\nshort\n" + b"y" * 200001
    f["crlf"] = b"one\r\ntwo\r\n\r\nthree\r\n"
    f["tabs"] = b"a\tb\tc\n\td\te\n1\t2\t3\t4\n"
    f["csv"] = b"name,age,city\nann,31,oslo\nbob,,rome\ncy\nd,1,2,3,4\n"
    f["dups"] = b"a\na\nA\nb\nb\nb\nc\na\nB\nb\n\n\n"
    f["fields"] = b"x 1 a\ny 1 a\ny 2 a\nz  2 b\nz 2 b\n"
    s = sorted(set(rng.choice(["apple", "banana", "cherry", "date", "fig", "grape", "kiwi", "lime"]) for _ in range(6)))
    f["s1"] = ("\n".join(s) + "\n").encode()
    f["s2"] = ("\n".join(sorted(set(s[::2] + ["eel", "zoo"]))) + "\n").encode()
    f["unsorted"] = b"b\na\nc\n"
    f["dates"] = b"@0\nbad\n2021-03-04 05:06\n\nMar 4 2021 next week\n2021-11-07 01:30\n@1614852367.5\n"
    f["nums"] = "".join(f"{i}\n" for i in range(1, 2001)).encode()
    import hashlib
    h = lambda name: hashlib.sha256(f[name]).hexdigest()
    f["sums"] = f"{h('a')}  a\n{h('b')} *b\n{h('empty')}  empty\n".encode()
    f["sums_bad"] = f"{h('a')}  a\n{h('a')}  b\n{h('a')}  missing\nnot a line\n# a comment\n".encode()
    f["sums_tag"] = (f"SHA256 (a) = {h('a')}\nMD5 (b) = {hashlib.md5(f['b']).hexdigest()}\n"
                     f"SHA256 (nonl) = {'0' * 64}\n").encode()
    f["o1"] = b"Hello, world!\n\x00\x01\x7f\x80\xff"
    f["rep"] = b"a" * 49 + b"b"
    f["floats"] = bytes.fromhex("0000803f000000c0db0f4940ffff7f7f0000c07f000080ff01000000") + \
        bytes.fromhex("182d4454fb2109400000000000000080")
    f["st"] = b"b 2\na 10\nc 1\na 2\nB 3\n\n10\n9\n-1\n1.5\n"
    f["hum"] = b"1K\n2M\n500\n1G\n-3K\n0.5k\n1.5M\n"
    f["mon"] = b"FEB\njan x\n Mar\nfoo\nDEC\napr\n"
    f["gen"] = b"1e3\nnan\n-inf\n0x10\n2\nabc\n-0\n0\n"
    f["nums2"] = b"10\n-2.5\n003\n-0\n0.50\n.5\n-.5\n1e2\n 7\n-\n12345678901234567890\n12345678901234567889\n"
    f["sums_none"] = b"nothing\nhere\n"
    f["sums_md5"] = f"{hashlib.md5(f['a']).hexdigest()}  a\n{hashlib.md5(f['nonl']).hexdigest()}  nonl\n".encode()
    f["odd name\\x"] = b"backslash\n"
    f["gw"] = b"foo bar foobar\nbarfoo foo\n  foo  \nfoo\n\n"
    f["gpats"] = b"alpha\nzeta\n"
    f["gbin"] = b"text line\nfoo\x00bar\nanother foo\n"
    f["gcase"] = b"Alpha\nALPHA\nalpha\nbeta\n"
    f["gctx"] = b"1\n2\nhit 3\n4\n5\n6\nhit 7\nhit 8\n9\n10\nhit 11\n12\n"
    f["gctx2"] = b"x\nhit y\nz\n"
    f["gre"] = (b"abc\naabbcc\na.c\nab\nabab\nx+y\n(paren)\n[bracket]\nback\\slash\ntab\there\n"
                b"  indented\n$dollar\n^caret\nfoo_bar foo-bar\n")
    return f


class Case:
    def __init__(self, args, stdin=b"", outs=(), env=None, known=None, tree=False, pre=None):
        self.args, self.stdin, self.outs, self.env, self.known = args, stdin, outs, env or {}, known
        self.tree, self.pre = tree, pre


def C(*args, stdin=b"", outs=(), env=None, known=None, tree=False, pre=None):
    """known: why this case is expected to differ (a gap in G or its library);
    tree: compare the whole directory afterwards (types, modes, contents, link
    targets, times); pre: a function of the directory, run before the case"""
    return Case(list(args), stdin, outs, env, known, tree, pre)


# fixture times: an old one (ls -l shows the year) and a recent one (the time)
OLD = int(time.mktime((2020, 1, 2, 3, 4, 5, 0, 0, -1)))
RECENT = int(time.time()) - 7200


def make_tree(d):
    """files and directories for the group 3 utilities (ls cp rm mkdir du touch)"""
    def w(path, data, mode=0o644):
        with open(os.path.join(d, path), "wb") as f:
            f.write(data)
        os.chmod(os.path.join(d, path), mode)
    for sub in ("tree", "tree/sub", "tree/sub/deep", "tree/empty", "emptydir"):
        os.mkdir(os.path.join(d, sub))
    w("tree/f1", b"one\n")
    w("tree/.hidden", b"h\n")
    w("tree/sub/f2", b"two two\n" * 100)
    w("tree/sub/deep/f3", b"x" * 5000)
    w("tree/run.sh", b"#!/bin/sh\n", 0o755)
    w("ro", b"read only\n", 0o444)
    w("exec", b"#!/bin/sh\n", 0o755)
    w("recent", b"new\n")
    w("big", b"z" * 70000)
    os.symlink("a", os.path.join(d, "link"))
    os.symlink("dir", os.path.join(d, "dlink"))
    os.symlink("nowhere", os.path.join(d, "dangling"))
    os.symlink("../f1", os.path.join(d, "tree/sub/up"))
    os.chmod(os.path.join(d, "tree/empty"), 0o700)
    for root, dirs, files in os.walk(d, topdown=False):
        for n in files + dirs:
            p = os.path.join(root, n)
            t = RECENT if n == "recent" else OLD
            os.utime(p, (t, t), follow_symlinks=False)
    os.utime(d, (OLD, OLD))


def snapshot(d, started):
    """the directory as a sorted list: path, type, permissions, size and
    content hash, link target, times (now: within a minute of the run)"""
    import hashlib
    out = []
    def when(t):
        return "now" if abs(t - started) < 60 else int(t)
    for root, dirs, files in os.walk(d):
        dirs.sort()
        for n in sorted(dirs + files):
            p = os.path.join(root, n)
            st = os.lstat(p)
            rel = os.path.relpath(p, d)
            kind = "l" if os.path.islink(p) else "d" if os.path.isdir(p) else "f"
            item = [rel, kind, oct(st.st_mode & 0o7777) if kind != "l" else ""]
            if kind == "f":
                item += [st.st_size, hashlib.sha1(open(p, "rb").read()).hexdigest()[:10]]
            if kind == "l":
                item.append(os.readlink(p))
            item += [when(st.st_mtime), when(st.st_atime) if kind == "f" else ""]
            out.append(tuple(item))
    return out


A_STDIN = None  # stdin=None in a case: the "a" fixture


CASES = {
    "cat": [
        C("a"), C(), C("-", stdin=b"in\n"), C("a", "-", "b", stdin=b"mid\n"),
        C("-n", "a", "nonl", "b"), C("-b", "blank", "a"), C("-s", "blank", "blank"),
        C("-A", "bin"), C("-v", "bin"), C("-e", "crlf"), C("-T", "tabs"), C("-t", "tabs"),
        C("-ns", "blank", "nonl", "blank"), C("--number", "--show-ends", "a"), C("-u", "a"),
        C("long"), C("-n", "long"), C("missing", "a"), C("dir"), C("-Z"), C("--nope"),
        C("--show"), C("--", "-n"), C("a b"), C("-E", stdin=b"x\ny"),
    ],
    "head": [
        C("a"), C("-n", "3", "a"), C("-3", "a"), C("-3c", "a"), C("-c", "5", "a"), C("-c", "-5", "nonl"),
        C("-n", "-2", "nonl"), C("-n", "-0", "a"), C("-n", "0", "a"), C("-c", "0", "a"), C("-n", "+3", "a"),
        C("a", "b"), C("-q", "a", "b"), C("-v", "a"), C("a", "missing", "dir", "-", stdin=b"x\n"),
        C("-n", "x", "a"), C("-c", "x", "a"), C("-n", "99999999999999999999999", "a"), C("-n", "1k", "nums"),
        C("-c", "2KB", "nums"), C("-c", "1b", "nums"), C("-n", "1MiB", "a"), C("-n", "2x", "a"),
        C("-z", "-n", "2", "bin"), C("-n", "-3", "long"), C("-c", "-299999", "long"), C("--lines=2", "a"),
        C("--li", "2", "a"), C("-n"), C("--verbose=1", "a"), C("-n", "", "a"), C("--bytes", "-1", "a", "b"),
        C("-n", "2", "-", stdin=b"1\n2\n3\n"), C("-n", "-1000", "nums"), C("-n", "-x", "a"), C("-n", "+99999999999999999999", "a"),
    ],
    "tail": [
        C("a"), C("-n", "3", "a"), C("-3", "a"), C("+3", "a"), C("-3c", "a"), C("+5c", "nonl"), C("-l", "a"),
        C("-c", "5", "nonl"), C("-c", "+5", "nonl"), C("-n", "+0", "a"), C("-n", "+1", "nonl"), C("-n", "0", "a"),
        C("-c", "0", "a"), C("a", "b"), C("-q", "a", "b"), C("-v", "nonl"), C("a", "missing", "dir", "-", stdin=b"x\n"),
        C("-n", "x", "a"), C("-c", "x", "a"), C("-n", "99999999999999999999999", "a"), C("-n", "1k", "nums"),
        C("-c", "2KB", "nums"), C("-c", "1b", "nums"), C("-2b", "nums"), C("-z", "-n", "2", "bin"), C("-n", "2", "long"),
        C("-c", "200001", "long"), C("--lines=2", "a"), C("-n"), C("-c", "5"), C("-n", "2", "-", stdin=b"1\n2\n3"),
        C("-n", "-3", "a"), C("+2", "a", "b"), C("-n", "1000", "nums"), C("-c", "-99999999999999999999", "a"), C("-n", "+x", "a"), C("-n", "-x", "a"),
    ],
    "wc": [
        C("a"), C("-l", "a"), C("a", "b"), C(stdin=b"one two\nthree\n"), C("-l", stdin=b"x\ny\n"),
        C("a", "dir", "missing"), C("missing", "a"), C("-L", "tabs", "crlf", "bin"), C("-w", "bin"), C("bin"),
        C("-c", "a", "-", stdin=b"abc"), C("--total=never", "a", "b"), C("--total=only", "a", "b"),
        C("--total=always", "a"), C("--total=al", "a"), C("--total=a", "a"), C("--total=x", "a"), C("-lw", "a"),
        C("-m", "a"), C("-clmwL", "a", "b", "long"), C("empty"), C("nonl", "blank"), C("-z"),
        C("-L", stdin=b"ab\tc\rxy\vz\fq\n"), C("-w", stdin=b"\x01\x02 \x7f a\xffb\n"),
    ],
    "tr": [C(*a, stdin=i) for a, i in [
        (("a-y", "b-z"), b"hello world\n"), (("-d", "l"), b"hello\n"), (("-s", "a-c "), b"aabbcc  dd\n"),
        (("-c", "a-z", "*"), b"hello\n"), ((), b""), (("a",), b""), (("-d", "a", "b"), b""), (("z-a", "x"), b""),
        (("[:upper:]", "[:lower:]"), b"Hi There\n"), (("[:lower:]", "[:upper:]"), b"Hi There\n"),
        (("abc", "x"), b"abc\n"), (("-t", "abc", "x"), b"abc\n"), (("\\\\", "/"), b"a\\b\n"),
        (("a-c", "[x*]"), b"abc\n"), (("a-f", "[x*2]yz"), b"abcdef\n"), (("[:lower:]", "[:digit:]"), b"abc\n"),
        (("-cd", "l\\n"), b"hello\n"), (("-s", "l"), b"hello\n"), (("\\157", "X"), b"hello\n"), (("a", ""), b"abc\n"),
        (("-ds", "l", "o"), b"helloo\n"), (("[=l=]", "L"), b"hello\n"), (("a-", "xy"), b"ab-\n"),
        (("[:alpha:]", "[x*]"), b"abc1\n"), (("[:foo:]", "x"), b"a\n"), (("a\\", "x"), b"a\\\n"),
        (("-s", "abc", "xyz"), b"aabbcc\n"), (("-s", "a", "b"), b"aaa\n"), (("-d",), b""), (("-ds", "a"), b""),
        (("[a*2]", "XYZ"), b"ab[*2]c\n"), (("[a*]", "x"), b""), (("-d", "[a*]"), b"ab\n"), (("a", "[b*x]"), b""), (("-c", "[:alnum:]\\n", "_"), b"a b,c!\n"),
        (("\\n\\t", "NT"), b"a\tb\n"), (("[:space:][:punct:]", "_"), b"a b.c\n"), (("-d", "[:digit:]"), None),
        (("\\001-\\377", "x"), b"ab\n"), (("a-z", "A-Z"), None), (("-s", "\\n"), b"a\n\n\nb\n"),
    ]],
    "cut": [
        C("csv"), C("-b", "1", "-f", "2", "csv"), C("-f", "0", "csv"), C("-f", "x", "csv"), C("-d", "ab", "-f", "1", "csv"),
        C("-d", ":", "csv"), C("-b", "2", "-d", ":", "csv"), C("-d,", "-f2", "csv"), C("-d,", "-f2", "-s", "csv"),
        C("-d,", "-f1,3-", "--output-delimiter=++", "csv"), C("-b", "1,3", "--output-delimiter=-", "csv"),
        C("-b", "1-2,2-3", "--output-delimiter=-", "csv"), C("-b", "1-2,3-4", "--output-delimiter=-", "csv"),
        C("-d,", "--complement", "-f2", "csv"), C("-c", "3-", "csv"), C("-b", "-2", "csv"), C("-f", "3-1", "csv"),
        C("-f", "", "csv"), C("-b", "1,,2", "csv"), C("-b", "99999999999999999999999", "csv"),
        C("-f", "18446744073709551615", "csv"), C("-d", "", "-f1", "csv"), C("-f-", "csv"), C("-b", "2-,1", "csv"),
        C("-f", "2", "tabs"), C("-f", "2-", "-s", "tabs", "nonl"), C("-b", "3-5", "long"), C("-f", "1", "missing", "csv"),
        C("-s", "-b", "1", "csv"), C("-f", "1 3", "tabs"), C("-f", "1-2-3", "tabs"), C("-z", "-b", "1-3", "bin"),
        C("-b", "1", "--complement", "nonl"), C("-d,", "-f", "4-", "csv"), C("-b", "5-9", stdin=b"abc\n"),
        C("--complement", "-b", "2-", "csv"), C("-f", "1,1,1", "tabs"), C("-b", "x", "csv"),
    ],
    "grep": [
        # patterns: basic, extended, fixed, several, from files
        C("alpha", "a"), C("-c", "alpha", "a"), C("-n", "beta", "a"), C("-v", "alpha", "a"), C("-i", "ZETA", "a"),
        C("-w", "zeta", "a"), C("-x", "x", "a"), C("-o", "a.", "a"), C("-on", "[a-z]*", "a"), C("-c", "", "a"),
        C("-E", "al(ph|b)a", "a"), C("al\\(ph\\)a", "a"), C("-G", "a\\{2\\}", "gre"), C("-E", "a{2}", "gre"),
        C("-F", "a.", "gre"), C("-F", "-e", "alpha", "-e", "beta", "a"), C("-e", "alpha", "-e", "beta", "a"),
        C("-e", "alpha", "-e", "zzz", "-c", "a"), C("alpha\nbeta", "a"), C("-F", "alpha\nbeta", "a"),
        C("-f", "gpats", "a"), C("-f", "empty", "a"), C("-v", "-f", "empty", "a"), C("-f", "gpats", "-e", "x", "a"),
        C("-f", "missing", "a"), C("-e", "", "a"), C("-v", "", "a"), C("-w", "", "gw"), C("-x", "", "blank"),
        C("-c", "", "empty"), C("-c", "x", "empty"), C("-o", "", "a"), C("-F", "", "a"), C("-e", "", "-e", "zzz", "a"),
        C("-F", "-x", "x", "a"), C("-F", "-w", "foo", "gw"), C("-iF", "ALPHA", "gcase"), C("-i", "alpha", "gcase"),
        C("-c", "-i", "ALPHA", "gcase"), C("-y", "alpha", "gcase"), C("-i", "--no-ignore-case", "ALPHA", "gcase"),
        # regular expressions: the syntaxes and GNU's additions
        C("a*b", "gre"), C("-E", "a+b", "gre"), C("a\\+b", "gre"), C("-E", "a|x", "gre"), C("a\\|x", "gre"),
        C("-E", "(ab)+", "gre"), C("-o", "-E", "(ab)+", "gre"), C("-E", "^$", "blank"), C("^$", "blank"),
        C("-n", "^$", "blank"), C("-E", "a**", "gre"), C("\\<foo\\>", "gre"), C("-o", "\\w\\+", "gre"),
        C("-ow", "foo", "gre"), C("-o", "[[:alpha:]]*", "gre"), C("-E", "[[:digit:]]", "a"), C("-e", "[.]", "gre"),
        C("-E", "a.c", "gre"), C("-F", "-o", "a.c", "gre"), C("^\\^", "gre"), C("\\$d", "gre"), C("$dollar", "gre"),
        C("a$b", "gre"), C("(paren)", "gre"), C("-E", "\\(paren\\)", "gre"), C("\\[bracket\\]", "gre"),
        C("[[]", "gre"), C("-E", "x\\+y", "gre"), C("x+y", "gre"), C("-E", "x+y", "gre"), C("back\\\\slash", "gre"),
        C("-w", "foo", "gw"), C("-w", "foo.*", "gw"), C("-x", "foo", "gw"), C("-w", "-o", "foo", "gw"),
        C("-c", "-w", "bar", "gw"), C("-x", "-v", "foo", "gw"), C("-wx", "foo", "gw"),
        # output control
        C("-o", "foo", "gw"), C("-on", "foo", "gw"), C("-ob", "foo", "gw"), C("-b", "alpha", "a"), C("-nb", "alpha", "a"),
        C("-ov", "foo", "gw"), C("-c", "-v", "foo", "gw"), C("-n", "-v", "foo", "gw"),
        C("-m1", "alpha", "a"), C("-m0", "alpha", "a"), C("-m2", "-c", "alpha", "a"), C("-m", "x", "alpha", "a"),
        C("-m", "-1", "alpha", "a"), C("--max-count=1", "-n", "alpha", "a"), C("-m1", "-v", "alpha", "a"),
        C("-q", "alpha", "a"), C("-q", "zzz", "a"), C("-q", "alpha", "missing", "a"), C("-q", "zzz", "missing"),
        C("-qs", "alpha", "missing"), C("-q", "-v", "alpha", "empty"),
        # several files, names, counts, lists
        C("alpha", "a", "b"), C("-h", "alpha", "a", "b"), C("-H", "alpha", "a"), C("-c", "alpha", "a", "b", "empty"),
        C("-l", "alpha", "a", "b", "empty"), C("-L", "alpha", "a", "b", "empty"), C("-L", "alpha", "empty"),
        C("-L", "zzz", "a", "b"), C("-l", "zzz", "a"), C("-lc", "alpha", "a", "b"), C("-cL", "alpha", "a", "empty"),
        C("-n", "alpha", "a", "b"), C("-nH", "alpha", "a"), C("-c", "alpha", "a", "b", "-h"),
        C("-lZ", "alpha", "a", "b"), C("-cZ", "alpha", "a", "b"), C("-HZ", "alpha", "a"), C("-nHZ", "alpha", "a"),
        C("-LZ", "zzz", "a", "b"), C("-l", "-v", "alpha", "a", "empty"),
        C("alpha", stdin=b"alpha\nbeta\n"), C("-H", "alpha", "-", stdin=b"alpha\nbeta\n"),
        C("--label=in", "-H", "alpha", stdin=b"alpha\nbeta\n"), C("--label=in", "-c", "alpha", "-", "a", stdin=b"alpha\n"),
        C("-c", "alpha", "-", "-", stdin=b"alpha\n"), C("-l", "alpha", stdin=b"alpha\n"), C("-L", "zzz", stdin=b"alpha\n"),
        C("alpha", stdin=b""), C("-c", "", stdin=b"\n\n"), C("x", stdin=b"x"), C("-v", "x", stdin=b"x"),
        # files and their ends
        C("line", "nonl"), C("-c", "line", "nonl"), C("no", "nonl"), C("-v", "first", "nonl"), C("-x", "second", "nonl"),
        C("-n", "", "nonl"), C("-c", "^$", "blank"), C("-v", "^$", "blank"), C("one", "crlf"), C("-x", "one", "crlf"),
        C("one$", "crlf"), C("-c", "", "crlf"), C("x", "long"), C("-c", "y", "long"), C("-c", "short", "long"),
        C("-o", "y\\{3\\}", "long"), C("x", "dups", "nonl", "blank"),
        # binary files
        C("a", "bin"), C("-c", "a", "bin"), C("-a", "a", "bin"), C("-l", "a", "bin"), C("-o", "a", "bin"),
        C("-v", "zzzz", "bin"), C("-I", "a", "bin"), C("--binary-files=text", "a", "bin"), C("-n", "a", "bin"),
        C("-q", "a", "bin"), C("foo", "gbin"), C("-c", "foo", "gbin"), C("-a", "foo", "gbin"), C("-n", "text", "gbin"),
        C("-v", "text", "gbin"), C("foo", "gbin", "a"), C("-H", "foo", "a", "gbin"), C("-Ic", "foo", "gbin"),
        C("-I", "foo", "gbin", "a"), C("--binary-files=without-match", "foo", "gbin"),
        C("--binary-files=binary", "foo", "gbin"), C("--binary-files=x", "foo", "gbin"), C("-U", "foo", "gbin"),
        C("-s", "foo", "gbin"), C("foo", stdin=b"x\x00\nfoo\n"), C("-a", "foo", stdin=b"x\x00\nfoo\n"),
        # null data
        C("-z", "alpha", "a"), C("-zc", "alpha", "a"), C("-zo", "alp", "a"), C("-z", "^beta", "a"), C("-z", "foo", "gbin"),
        # errors
        C("alpha", "missing"), C("alpha", "missing", "a"), C("-s", "alpha", "missing"), C("-s", "alpha", "missing", "a"),
        C("alpha", "dir"), C("alpha", "dir", "a"), C("-s", "alpha", "dir"), C("-c", "alpha", "dir", "a"),
        C("-E", "(", "a"), C("-E", "a)", "a"), C("-E", "[", "a"), C("[", "a"), C("a\\", "a"), C("\\(", "a"), C("\\)", "a"),
        C("-E", "a{2,1}", "a"), C("-E", "*a", "a"), C("-E", "a{1", "a"), C("[[:foo:]]", "a"), C("[z-a]", "a"), C("\\{1\\}", "a"),
        C("-E", "(a", "-e", "b", "a"), C("-F", "(", "a"), C("-e", "alpha", "-e", "\\(", "a"),
        C(), C("-e"), C("-f"), C("-z"), C("-E"), C("--nosuch", "a"), C("-Q", "alpha", "a"), C("-m"), C("--regexp"),
        C("--binary-files"), C("-P", "a", "a", known="-P (Perl regular expressions) isn't built"),
        # GNU's own rules: operators with nothing to repeat, braces, stray backslashes, brackets
        C("-E", "*a", "a"), C("-E", "+a", "a"), C("-E", "?a", "a"), C("-E", "{1}a", "a"), C("-E", "(*a)", "a"),
        C("-E", "a|*b", "a"), C("-E", "^*a", "a"), C("-E", "a{1", "gre"), C("-E", "a{x}", "a"), C("-E", "{", "gre"),
        C("-E", "a{,2}", "a"), C("-E", "a{1,", "gre"), C("-E", "a)", "gre"), C("-E", ")", "gre"), C("-E", "()", "a"),
        C("\\a", "a"), C("\\/", "a"), C("\\ ", "a"), C("-E", "\\a", "a"), C("-E", "\\-", "a"), C("\\{1\\}", "a"),
        C("\\+a", "gre"), C("\\?a", "gre"), C("a\\{1", "a"), C("[^", "a"), C("a[", "a"), C("[a", "a"),
        C("-E", "[[.a.]", "a"), C("\\a\\b\\c", "a"), C("-w", "\\a", "a"), C("*a", "gre"), C("\\(*a\\)", "gre"),
        C("a\\|*b", "gre"), C("\\(^a\\)", "a"), C("a\\{1,2", "a"), C("a\\{x\\}", "a"), C("\\1", "a"), C("-E", "\\1", "a"),
        # option forms
        C("--regexp=alpha", "a"), C("--count", "alpha", "a"), C("--no-filename", "alpha", "a", "b"),
        C("--with-filename", "alpha", "a"), C("--ignore-case", "ZETA", "a"), C("--word-regexp", "zeta", "a"),
        C("--only-matching", "al", "a"), C("--files-with-matches", "alpha", "a"), C("--files-without-match", "zzz", "a"),
        C("--invert-match", "-c", "alpha", "a"), C("--line-number", "beta", "a"), C("--byte-offset", "beta", "a"),
        C("--quiet", "alpha", "a"), C("--silent", "alpha", "a"), C("--no-messages", "alpha", "missing"),
        C("--max-count=1", "alpha", "a"), C("--max=1", "alpha", "a"), C("--line-r", "x", "a"), C("--null", "-l", "alpha", "a"),
        C("--text", "a", "bin"), C("--null-data", "-c", "alpha", "a"), C("--extended-regexp", "a|b", "a"),
        C("--fixed-strings", "a.", "gre"), C("--basic-regexp", "a\\+b", "gre"), C("--file=gpats", "a"),
        C("-e", "alpha", "--", "a"), C("--", "-x", "a"), C("-e", "-x", "a"), C("-c", "alpha", "a", "-h"),
        C("-ci", "ALPHA", "gcase"), C("-nic", "alpha", "gcase"), C("-ie", "alpha", "gcase"), C("-ealpha", "a"),
        C("-m1n", "alpha", "a"), C("-nm1", "alpha", "a"),
        # context
        C("-A1", "hit", "gctx"), C("-B1", "hit", "gctx"), C("-C1", "-n", "hit", "gctx"), C("-2", "hit", "gctx"),
        C("-1", "-n", "hit", "gctx"), C("-o", "-A1", "hit", "gctx"), C("-o", "-B1", "hit", "gctx"), C("-c", "-A1", "hit", "gctx"),
        C("-l", "-A1", "hit", "gctx"), C("-L", "-A1", "zzz", "gctx"), C("-q", "-A1", "hit", "gctx"),
        C("-v", "-A1", "-n", "^[0-9]*$", "gctx"), C("-v", "-B1", "-n", "^[0-9]*$", "gctx"), C("-m1", "-A2", "hit", "gctx"),
        C("-m2", "-A1", "-n", "hit", "gctx"), C("-m1", "-A1", "-c", "hit", "gctx"), C("-m1", "-B2", "-n", "hit", "gctx"),
        C("-A1", "hit", "gctx", "gctx2"), C("-A1", "-h", "hit", "gctx", "gctx2"), C("-B1", "hit", "gctx", "gctx2"),
        C("--group-separator=XX", "-A0", "hit", "gctx"), C("-A0", "hit", "gctx"), C("-B0", "hit", "gctx"),
        C("--no-group-separator", "-A1", "hit", "gctx"), C("--group-separator=", "-A1", "hit", "gctx"),
        C("-A1", "-b", "hit", "gctx2"), C("-B2", "-H", "hit", "gctx2"), C("-C1", "-nb", "hit", "gctx"),
        C("-A", "1", "-B", "0", "hit", "gctx"), C("-A1", "-ob", "hit", "gctx"), C("--context=1", "hit", "gctx2"),
        C("--context", "hit", "gctx2"), C("-C", "hit", "gctx2"), C("-A", "x", "hit", "gctx"), C("-A", "-1", "hit", "gctx"),
        C("-B", "", "hit", "gctx"), C("-B100", "hit", "gctx"), C("-A100", "hit", "gctx"), C("-B3", "-n", "hit", "gctx"),
        C("-A1", "-B1", "-n", "hit", "gctx"), C("-C1", "-A0", "-n", "hit", "gctx"), C("-A0", "-C1", "-n", "hit", "gctx"),
        C("-2", "-A0", "-n", "hit", "gctx"), C("-A1", "-i", "HIT", "gctx"), C("-A1", "-w", "hit", "gctx"),
        C("-A1", "-s", "hit", "missing", "gctx"), C("-A1", "-z", "hit", "gctx"), C("-A1", "hit", stdin=b"x\nhit\ny\nz\nhit\n"),
        C("-A1", "-n", "alpha", "a"), C("-C2", "-n", "alpha", "a"), C("-B2", "gamma", "a", "b"), C("-A2", "-c", "gamma", "a", "b"),
        C("-A1", "a", "bin"), C("-A1", "-a", "foo", "gbin"), C("-A1", "foo", "gbin"), C("-A1", "-Z", "-H", "hit", "gctx2"),
        C("-A1", "-e", "hit 3", "-e", "hit 11", "gctx"), C("-A1", "-x", "hit 7", "gctx"), C("-B1", "-F", "hit", "gctx"),
        C("-A1", "--label=L", "-H", "hit", stdin=b"hit\nx\n"), C("-A1", "hit", "empty"), C("-A1", "^$", "blank"),
        C("-C1", "-n", "^$", "blank"), C("-B1", "-A2", "-n", "two", "blank"), C("-A1", "-c", "hit", "gctx"),
        C("-NUM", "hit", "gctx"), C("-1x", "hit", "gctx"), C("-12", "hit", "gctx2"), C("-A1", "--", "hit", "gctx"),
    ],
    "uniq": [
        C("dups"), C("-c", "dups"), C("-d", "dups"), C("-u", "dups"), C("-i", "dups"), C("-D", "dups"),
        C("--all-repeated=separate", "dups"), C("--all-repeated=prepend", "dups"), C("--all-repeated=x", "dups"),
        C("--group", "dups"), C("--group=prepend", "dups"), C("--group=append", "dups"), C("--group=both", "dups"),
        C("--group=a", "dups"), C("-f", "1", "-c", "fields"), C("-s", "1", "-w", "1", stdin=b"ab1\nab2\nxb1\n"),
        C("dups", "v", "w"), C("-f", "x", "dups"), C(stdin=b"a\na"), C("-dc", "dups"), C("-D", "-c", "dups"),
        C("missing"), C("dups", "out", outs=("out",)), C("-w", "0", "dups"), C("-s", "99999999999999999999", "dups"),
        C("-c", "a"), C("-z", "bin"), C("-ic", "dups"), C("-u", "-d", "dups"), C("--group", "-c", "dups"),
        C("-f", "2", "fields"), C("blank"), C("-", stdin=b"x\nx\n"), C("-D", "--all-repeated=none", "dups"),
    ],
    "tee": [
        C("t1", "t2", stdin=b"hi\n", outs=("t1", "t2")), C("t1", "nodir/x", stdin=b"hi\n", outs=("t1",)),
        C("-a", "a", stdin=b"more\n", outs=("a",)), C("dir", stdin=b"x\n"), C("-", stdin=b"y\n", outs=("-",)),
        C(stdin=b"only stdout\n"), C("-p", "t1", stdin=b"q\n", outs=("t1",)), C("--output-error=warn", "t1", stdin=b"z"),
        C("-i", "t1", stdin=None, outs=("t1",)), C("-x"), C("t1", "t1", stdin=b"twice\n", outs=("t1",)),
        C("long", stdin=b"overwrite\n", outs=("long",)),
    ],
    "seq": [C(*a) for a in [
        ("3",), ("2", "4"), ("1", "2", "9"), ("5", "1"), ("5", "-2", "0"), ("0.5", "0.25", "1.5"), ("1", "0.1", "1.3"),
        ("-w", "8", "11"), ("-w", "-1", "1"), ("-s,", "3"), ("-s", "", "3"), ("-f", "%03g", "3"), ("-f", "x%.2fy", "1", "2"),
        ("x",), ("1", "0", "3"), (), ("1", "2", "3", "4"), ("1e2", "1e2"), ("1", "1.0", "3"),
        ("18446744073709551615", "18446744073709551617"), ("-f", "%d", "3"), ("-f", "%g %g", "3"), ("1.5e3", "1.5e3"),
        ("0x10", "0x11"), ("-w", "1", "0.5", "2"), ("3", "-1", "1.5"), ("--", "-3", "-1"), ("-3", "-1"), ("1", "nan", "3"),
        ("inf", "1"), ("0", "0.1", "1"), ("-f", "%%%g", "2"), ("-f", "abc", "1"), ("-f", "%", "1"), ("-w", "-f", "%g", "1"),
        ("-w", "0.1", "0.1", "0.35"), ("10", "-3", "-5"), ("0", "7", "100"), ("007", "9"), ("1", "000", "3"),
        ("2.50", "4"), ("-w", "1e1", "12"), ("+5", "7"), ("-s", ":", "-w", "9", "11"), ("99999999999999999998", "2", "100000000000000000003"),
        ("1", "3", "1"), ("-1e-2", "0.005", "0"), ("-0", "1"), ("1", "-0", "3"),
    ]],
    "comm": [
        C("s1", "s2"), C("-12", "s1", "s2"), C("-3", "s1", "s2"), C("--output-delimiter=::", "s1", "s2"),
        C("--total", "s1", "s2"), C("unsorted", "s2"), C("--check-order", "unsorted", "s2"),
        C("--nocheck-order", "unsorted", "s2"), C("s1"), C(), C("s1", "s2", "a"), C("missing", "s1"),
        C("-123", "s1", "s2"), C("-", "s1", stdin=b"banana\nzz\n"), C("--output-delimiter=", "s1", "s2"),
        C("-z", "s1", "s2"), C("-", "s1", stdin=b"a"), C("unsorted", "unsorted"), C("s2", "unsorted"),
        C("--check-order", "s1", "unsorted"), C("-13", "--total", "s1", "s2"), C("empty", "s1"), C("s1", "empty"),
        C("dir", "s1"), C("--output-delimiter=x", "--output-delimiter=y", "s1", "s2"), C("-2", "nonl", "s1"),
    ],
    "cksum": [
        C("a"), C("a", "empty", "bin"), C(stdin=b"hello\n"), C("-", stdin=b"hello\n"), C("-a", "md5", "a"),
        C("-a", "sha256", "a", "empty"), C("-a", "sha256", "--untagged", "a"), C("-a", "bsd", "a", "long"),
        C("-a", "sysv", "a", "long"), C("-a", "sha1", "bin"), C("-a", "sha224", "a"), C("-a", "sha384", "a"),
        C("-a", "sha512", "long"), C("-a", "foo", "a"), C("missing", "a"), C("dir"), C("-a", "crc", "long"),
        C("-c", "sums_tag"), C("-a", "sha256", "-c", "sums_tag"), C("-a", "bsd", stdin=b""), C("-a", "md5", "-z", "a"),
        C("-a", "sha256", "odd name\\x"),
    ],
    "sha256sum": [
        C("a"), C("a", "b", "empty"), C(stdin=b"hello\n"), C("--tag", "a"), C("-b", "a"), C("-z", "a"),
        C("missing", "dir", "a"), C("-c", "sums"), C("-c", "sums_bad"), C("-c", "--quiet", "sums_bad"),
        C("-c", "--status", "sums_bad"), C("-c", "--status", "sums"), C("-c", "-w", "sums_bad"),
        C("-c", "--strict", "sums_bad"), C("-c", "--ignore-missing", "sums_bad"), C("-c", "sums_none"),
        C("-c", stdin=b"zz  a\n"), C("-c", "sums_tag"), C("-c", "missing"), C("odd name\\x"),
        C("--tag", "odd name\\x"), C("-c", "-", stdin=None), C("-c", "sums", "sums_bad"), C("long", "bin"),
    ],
    "md5sum": [C("a", "bin", "long"), C("--tag", "nonl"), C("-c", "sums_md5"), C("-c", "sums"), C("-c", "sums_tag")],
    "sha1sum": [C("a", "bin", "empty")],
    "sha512sum": [C("a", "bin", "long"), C("--tag", "empty")],
    "od": [C(*a) for a in [
        ("o1",), ("-c", "o1"), ("-An", "-tx1", "o1"), ("-t", "d2", "o1"), ("-t", "u4", "-Ad", "o1"),
        ("-t", "x8", "-Ax", "o1"), ("-t", "f4", "o1"), ("-t", "f8", "o1"), ("-a", "o1"), ("-b", "o1"), ("-tx1z", "o1"),
        ("-N", "5", "-j", "2", "-c", "o1"), ("-w4", "-tx1", "o1"), ("-c", "rep"), ("-v", "-c", "rep"),
        ("-t", "x1", "-t", "c", "o1"), ("-t", "q1", "o1"), ("-t", "x3", "o1"), ("-tx2", "--endian=big", "o1"),
        ("-j", "100", "o1"), ("-tf2", "o1"), ("-t", "f4", "floats"), ("-t", "fD", "floats"), ("-t", "d1", "bin"),
        ("-t", "o8", "bin"), ("-t", "dL", "-t", "x4z", "o1"), ("-d", "o1"), ("-s", "-x", "o1"), ("-i", "o1"),
        ("-l", "o1"), ("-o", "o1"), ("-w", "-tx1", "long"), ("-w3", "-tx2", "o1"), ("o1", "missing"),
        ("o1", "a"), ("-j", "10", "o1", "a"), ("-N", "0", "o1"), ("empty",), ("-A", "y", "o1"), ("-tx1", "-"),
        ("-t", "u1", "-t", "d8", "-t", "a", "o1"), ("--endian=middle", "o1"), ("-tx2z", "nonl"),
    ]] + [C("-tfL", "o1", known="no long double in G")],
    "printf": [C(*a) for a in [
        ("%d %i %o %u %x %X|%5d|%-5d|%05d|%+d|% d\\n", "42", "42", "42", "42", "255", "255", "42", "42", "42", "42", "42"),
        ("%s %b %q\\n", "a b", "x\\ty", "it's"), ("%c%c\\n", "hello", "w"),
        ("%f %e %g %.2f %10.3e %G\\n", "3.14159", "3.14159", "0.0001", "2.5", "12345", "1e20"),
        ("%d\\n", "0x1F", "010", "'A", '"B', "-5"), ("%s-%s\\n", "a", "b", "c"), ("no args %d %s|\\n",),
        ("%d\\n", "abc", "12x", "99999999999999999999"), ("%z\\n", "1"), ("\\101\\x42\\u00e9\\n",),
        ("%.3s|%*d|%-*d|\\n", "abcdef", "5", "42", "4", "7"), ("%%|%5%|\\n",), ("a\\cb",),
        ("%b\\n", "a\\0101b\\c tail"), (), ("%s\\n", "--", "-x"), ("%i %d\\n", "1.5", " 7"), ("%x\\n", "-1"),
        ("%u\\n", "-1"), ("%.0f %.0f\\n", "0.5", "1.5"), ("%q\\n", "a b", "", "x$y", "n\nl"), ("plain\\n", "extra"),
        ("%#x %#o %.5d %8.3f|%-8s|\\n", "255", "8", "42", "3.14159", "ab"), ("%s", "no newline"), ("%5c|\\n", "x"),
        ("%.*f\\n", "2", "3.14159"), ("%*s|\\n", "-6", "ab"), ("%e\\n", "inf"), ("%d\\n", "'"), ("\\q\\n",),
        ("%ld %hd %jd\\n", "1", "2", "3"), ("%5.2s|\\n", "abcdef"), ("%o\\n", "0x10"),
        ("%b\\n", "\\x41\\0\\101"), ("%b|\\n", "\\c"),
    ]] + [C("%a\\n", "1", known="no long double: %a prints the double's layout (0x1p+0, GNU 0x8p-3)"),
          C("%f\\n", "1e400", known="no long double: 1e400 overflows a double (GNU prints all 401 digits)")],
    "expr": [C(*a.split("\x01")) for a in [
        "1\x01+\x012", "10\x01/\x013", "10\x01%\x013", "2\x01*\x013\x01+\x011", "(\x011\x01+\x012\x01)\x01*\x013",
        "5\x01>\x013", "a\x01<\x01b", "abc\x01=\x01abc", "0\x01|\x015", "0\x01&\x015", "\x01|\x01",
        "abc\x01:\x01a\\(.\\)c", "abcd\x01:\x01a.*", "abc\x01:\x01x", "length\x01hello", "substr\x01hello\x012\x013",
        "index\x01hello\x01l", "match\x01abc\x01ab*", "99999999999999999999\x01+\x011", "1\x01/\x010", "1\x01+",
        "a\x01+\x011", "+\x01length", "10\x01-\x01-3", "3\x01=\x0103", "-5\x01<\x012", "abc\x01<\x01abd", "1\x012",
        "substr\x01hello\x010\x012", "index\x01abc\x01", "\x01:\x01", "abc\x01:\x01\\(x\\)*", "a\x01:\x01[a-",
        "9223372036854775807\x01+\x011", "-9223372036854775808\x01-\x011", "3\x01*\x0199999999999999999999",
        "100000000000000000000\x01/\x017", "1\x01+\x011\x01+\x011", "abc\x01:\x01a\\(b\\)\\(c\\)", "length",
        "substr\x01abc\x012", "1\x01=\x011\x01=\x011", "a\x01:\x01b\x01:\x01c", "(\x01+\x011", "abc\x01:\x01^a",
        "\x01=\x01", "x\x01|\x010", "0\x01|\x01", "1\x01|\x011\x01/\x010", "0\x01&\x011\x01/\x010",
        "substr\x01hello\x012\x01-1", "substr\x01hello\x01x\x011", "-7\x01%\x012", "-7\x01/\x012", "00",
        "-0", "--\x015\x01+\x015", ")", "(\x011", "1\x01)", "12345678901234567890123\x01*\x01-98765432109876543210",
        "abc\x01:\x01.*\\(b\\)", "a.c\x01:\x01a\\.c", "aaa\x01:\x01a\\{2\\}", "x\x01!=\x01y", "2\x01>=\x0110",
        "b\x01>=\x01a", "index\x01hello\x01xyzo", "match\x01hello\x01\\(h\\)\\(e\\)",
    ]] + [C()],
    "sort": [C(*a) for a in [
        ("st",), ("-n", "st"), ("-r", "st"), ("-f", "st"), ("-u", "st"), ("-k2,2n", "st"), ("-k2n", "-k1,1", "st"),
        ("-t", " ", "-k2", "st"), ("-s", "-k1,1", "st"), ("-n", "-u", "st"), ("-g", "st"), ("-h", "st"), ("-c", "st"),
        ("-C", "st"), ("-b", "-k2", "st"), ("-d", "st"), ("-z", "st"), ("-k1.2", "st"), ("-k1,1r", "-k2n", "st"),
        ("-M", "st"), ("missing", "st"), ("-k", "0", "st"), ("-k", "1.0", "st"), ("-k", "x", "st"), ("-t", "ab", "st"),
        ("-n", "-g", "st"), ("-c", "-u", "st"), ("-k1,1", "-k", "2.3b,2.4", "-k3nr", "st"), ("-S", "1K", "st"),
        ("-S", "x", "st"), ("-h", "hum"), ("-M", "mon"), ("-g", "gen"), ("-m", "st", "st"), ("-o", "out", "st"),
        ("-n", "nums2"), ("-rn", "nums2"), ("-un", "nums2"), ("-c", "nums2"), ("a", "b"), ("-u", "dups"), ("-f", "-u", "dups"),
        ("-k2", "fields"), ("-k2,2", "-k1,1r", "fields"), ("-t", ",", "-k2,2n", "csv"), ("-t", ",", "-k3", "csv"),
        ("long", "bin"), ("-S", "2b", "a", "b", "st"), ("-S", "100b", "-n", "nums"), ("-m", "s1", "s2"),
        ("-i", "bin"), ("-df", "a"), ("-k1.3,1.4", "a"), ("-k2.2b,2.3b", "a"), ("-r", "-k1,1", "st"), ("empty",),
        ("-k", "1,1", "-k", "1,1", "-u", "dups"), ("-c", "-", "a"),
    ]] + [C("-V", "st", known="version sort (-V) not implemented"), C("-o", "st", "st", outs=("st",)), C("-z", stdin=b"b\x00a\x00c"), C("-t", "\\0", "-k2", stdin=b"x\x00b\ny\x00a\n")],
    "mkdir": [C(*a, tree=True) for a in [
        ("new",), ("-p", "x/y/z"), ("-v", "n1", "n2"), ("dir",), ("a",), ("-p", "dir"), ("-p", "a/b"),
        ("missing/x",), ("-m", "700", "m7"), ("-m", "u=rwx,g=rx,o=", "mm"), ("-m", "a+t", "mt"), ("-m", "bad", "x"),
        ("-m", "=r", "mr"), ("-pm", "711", "p1/p2"), (), ("-pv", "v1/v2/v3"), ("-m", "g=u", "gu"), ("-m", "+x", "px"),
        ("-m", "1777", "sticky"), ("-m", "go-rx", "gr"), ("x/",), ("-p", "tree/sub/new/"), ("-p", "tree//two//"),
        ("-m", "u+s", "us"), ("-m", "a=rwX", "ax"), ("-m", "0", "zero"), ("-m", "88", "x"), ("-m", "u+", "up"),
        ("n", "n"), ("-p", "n", "n"), ("-v", "-p", "dir/a/b"), ("--mode=755", "lm"), ("-m", "o=g", "og"),
        ("-p", "link/x"), ("-p", "dangling/x"), ("-p", "dlink/new"),
    ]],
    "touch": [C(*a, tree=True) for a in [
        ("new",), ("a",), ("-c", "missing"), ("-c", "a"), ("-a", "a"), ("-m", "a"), ("-d", "2021-03-04 05:06:07", "a"),
        ("-d", "@1600000000", "a", "new"), ("-d", "@1600000000.5", "a"), ("-t", "202103040506", "a"),
        ("-t", "2103040506.07", "a"), ("-t", "03040506", "a"), ("-t", "bad", "a"), ("-d", "bad", "a"),
        ("-r", "recent", "a"), ("-r", "missing", "a"), ("-h", "link"), ("-h", "-d", "@0", "dangling"), ("dangling",),
        ("nodir/x",), ("dir",), ("--time=atime", "-d", "@5", "a"), ("--time=bad", "a"), ("-t", "2101010000", "-d", "@1", "a"),
        (), ("-d", "2021-02-30", "a"), ("-d", "2021-03-04", "a"), ("-d", "2021-03-04T05:06", "a"), ("-am", "-d", "@7", "a"),
        ("-d", "@-1.5", "a"), ("-c", "-h", "missing"), ("-t", "199912312359.60", "a"), ("-t", "6901010000", "a"),
        ("-d", "@1e3", "a"), ("--time=mtime", "-r", "recent", "a"), ("-d", "2021-03-04 05:06:07.123456789", "new"),
        ("-r", "dlink", "a"), ("-h", "-r", "dlink", "a"), ("ro",), ("-t", "1301010000", "a"),
        ("-d", "Mar 4 2021 05:06 UTC", "a"), ("-d", "2021-03-04 +3 days", "a"),
    ]],
    "rm": [C(*a[0], stdin=a[1], tree=True) for a in [
        (("a",), b""), (("a", "b", "missing"), b""), (("-f", "missing", "a"), b""), (("dir",), b""), (("-d", "dir"), b""),
        (("-d", "tree"), b""), (("-r", "tree"), b""), (("-rv", "tree"), b""), (("-rf", "tree", "missing"), b""),
        (("-v", "a", "link"), b""), (("-r", "dlink"), b""), (("-r", "dlink/"), b""), (("dangling",), b""), ((), b""),
        (("-f",), b""), (("-r", "."), b""), (("-r", "tree/.."), b""), (("-i", "a", "b"), b"y\nn\n"),
        (("-ri", "tree"), b"y\ny\nn\ny\ny\ny\ny\ny\ny\ny\n"), (("-I", "a", "b", "s1", "s2"), b"n\n"),
        (("-I", "a", "b", "s1", "s2"), b"y\n"), (("-rI", "tree"), b"y\n"), (("ro",), b""), (("-i", "ro", "empty"), b"y\ny\n"),
        (("-rv", "tree/"), b""), (("-r", "tree/sub", "tree"), b""), (("-dv", "emptydir", "tree/empty"), b""),
        (("--interactive=never", "a"), b""), (("--interactive=bad", "a"), b""), (("-v", "-r", "emptydir"), b""),
        (("-R", "tree/sub/deep"), b""), (("-r", "nodir/x"), b""), (("a/",), b""), (("-f", "a/"), b""),
        (("-d", "dlink"), b""), (("-i", "dlink"), b"y\n"),
    ]],
    "du": [C(*a) for a in [
        (), ("tree",), ("-a", "tree"), ("-s", "tree"), ("-sh", "tree", "big"), ("-h", "-a", "tree"), ("-b", "-a", "tree"),
        ("--apparent-size", "-a", "tree"), ("-c", "tree", "a"), ("-d", "1", "."), ("--max-depth=0", "tree"), ("-S", "tree"),
        ("-L", "-a", "tree"), ("tree", "tree"), ("tree", "tree/sub"), ("tree/sub", "tree"), ("-l", "tree", "tree"),
        ("missing", "tree"), ("-m", "big"), ("-k", "-a", "tree"), ("-B", "512", "tree"), ("-B", "1M", "big"),
        ("-B", "x", "tree"), ("-d", "x", "tree"), ("-s", "-d", "1", "tree"), ("--inodes", "tree"), ("-0", "tree"),
        ("link", "dlink"), ("-L", "dlink"), ("-D", "dlink"), ("-ah", "tree"), ("--si", "big", "long"), ("-x", "tree"),
        ("-cs", "a", "b", "big"), ("-h", "long", "big", "nums"), ("-b", "long"), ("-sb", "."), ("-a", "-d", "1", "tree"),
        ("--si", "-a", "tree"), ("-B", "1K", "-a", "tree"), ("-shc", "tree", "long"), ("-s", "-d", "0", "tree"), ("",),
        ("-S", "-a", "--apparent-size", "tree"), ("tree/",), ("-a", "tree//sub"),
    ]],
    "cp": [C(*a[0], stdin=a[1], tree=True) for a in [
        (("a", "c"), b""), (("a", "dir"), b""), (("a", "b", "dir"), b""), (("a", "b", "c"), b""), (("a",), b""), ((), b""),
        (("missing", "c"), b""), (("dir", "c"), b""), (("-r", "tree", "t2"), b""), (("-r", "tree", "dir"), b""),
        (("-rv", "tree", "t2"), b""), (("-a", "tree", "t2"), b""), (("-p", "ro", "c"), b""), (("ro", "c"), b""),
        (("exec", "c"), b""), (("a", "a"), b""), (("a", "b"), b""), (("-n", "a", "b"), b""), (("-u", "a", "recent"), b""),
        (("-u", "recent", "a"), b""), (("-i", "a", "b"), b"y\n"), (("-i", "a", "b"), b"n\n"), (("-l", "a", "c"), b""),
        (("-s", "a", "c"), b""), (("-s", "a", "dir/c"), b""), (("link", "c"), b""), (("-P", "link", "c"), b""),
        (("-r", "dlink", "c"), b""), (("-rL", "dlink", "c"), b""), (("-r", "tree", "tree/sub"), b""), (("-r", "tree", "a"), b""),
        (("a", "dir/"), b""), (("a", "nodir/x"), b""), (("--parents", "tree/sub/f2", "dir"), b""), (("-t", "dir", "a", "b"), b""),
        (("-rT", "tree", "dir"), b""), (("-v", "a", "b", "dir"), b""), (("--preserve=bad", "a", "c"), b""),
        (("--preserve=mode,timestamps", "exec", "c"), b""), (("--remove-destination", "a", "ro"), b""), (("-f", "a", "ro"), b""),
        (("a", "ro"), b""), (("-r", "emptydir", "e2"), b""), (("dangling", "c"), b""), (("-P", "dangling", "c"), b""),
        (("-a", "link", "c"), b""), (("-r", "tree", "dir", "a"), b""), (("-rv", "tree", "emptydir"), b""), (("a", "dir/x/"), b""),
        (("-r", "tree/", "t3"), b""), (("-T", "a", "dir"), b""), (("-T", "a", "b", "c"), b""), (("-t", "a", "b"), b""),
        (("-p", "recent", "c"), b""), (("a", "dlink"), b""), (("-H", "-r", "dlink", "c"), b""), (("-rl", "tree", "t4"), b""),
        (("--parents", "a", "nodir"), b""), (("-r", "tree/sub", "tree/sub/deep/again"), b""),
    ]],
    "env": [C(*a, env={"FOO": "1", "BAR": "two words"}) for a in [
        (), ("-i",), ("-i", "A=1", "B=2"), ("-i", "-0", "A=1"), ("-0",), ("-i", "-0", "A=1", "true"), ("-u", "FOO"),
        ("-u", "FOO", "-u", "BAR"), ("-i", "-u", "A", "A=1"), ("-u", "A=b", "true"), ("-i", "=x"), ("-i", "A=1", "-i"),
        ("-z",), ("-C", "nodir", "true"), ("-C", "dir"), ("-C", "dir", "sh", "-c", "basename \"$(pwd)\""), ("-i", "nosuch"), ("-i", "./a"),
        ("--", "-i"), ("-i", "A=1", "printenv", "A"), ("-",), ("-", "X=1"), ("--unset",), ("FOO=3", "printenv", "FOO"),
        ("-i", "PATH=/usr/bin:/bin", "sh", "-c", "echo $A; exit 3"), ("-i", "A=1", "A=2"), ("-i", "B=", "C=x=y"),
        ("--ignore-environment", "--null", "Z=9"), ("--unset=FOO", "--chdir=dir", "sh", "-c", "basename \"$(pwd)\"; echo ${FOO-unset}"), ("-iu", "X", "Y=1"),
        ("sh", "-c", "kill -TERM $$"), ("-i", "dir"),
    ]],
    "timeout": [C(*a) for a in [
        (), ("1",), ("x", "sleep", "1"), ("-s", "FOO", "1", "true"), ("-s", "0", "0.1", "sleep", "0.3"), ("0.1", "sleep", "1"),
        ("-v", "0.1", "sleep", "1"), ("-s", "INT", "-v", "0.1", "sleep", "1"), ("--preserve-status", "0.1", "sleep", "1"),
        ("-k", "0.1", "-s", "CONT", "0.1", "sleep", "1"), ("0", "true"), ("1", "sh", "-c", "exit 7"), ("1", "nosuch"),
        ("1", "./a"), ("1", "sh", "-c", "kill -USR1 $$"), ("--foreground", "0.1", "sleep", "1"), ("-s", "9", "0.1", "sleep", "1"),
        ("1", "sh", "-c", "echo hi; echo err >&2"), ("-z", "1", "true"), ("-k", "x", "1", "true"), ("1d", "true"),
        ("inf", "true"), ("-s", "SIGHUP", "0.05", "sleep", "1"), ("--signal=TERM", "0.05", "sleep", "1"),
        ("--foreground", "-s", "KILL", "0.05", "sleep", "1"), ("-k", "0.05", "0.05", "sh", "-c", "trap '' TERM; sleep 1"),
        ("--preserve-status", "-s", "KILL", "0.05", "sleep", "1"), ("-v", "--foreground", "-k", "0.05", "0.05", "sh", "-c", "trap '' TERM; sleep 1"),
        ("0.5", "cat"), ("1", "--", "true"), ("--kill-after=0.1", "0.05", "sleep", "1"),
    ]],
    "date": [C(*a, env={"TZ": tz}) for tz in ("UTC", "America/New_York", "Europe/Oslo") for a in [
        ("-d", "2021-03-04 05:06:07.123456789"), ("-d", "@0"), ("-u", "-d", "@0"), ("-d", "@1.5", "+%s.%N"),
        ("-d", "2021-03-04 05:06:07.123456789", "+%a|%A|%b|%B|%h|%c|%C|%d|%D|%e|%F|%g|%G|%H|%I|%j|%k|%l|%m|%M"),
        ("-d", "2021-03-04 15:06:07.123456789", "+%n%t|%N|%3N|%6N|%p|%P|%q|%r|%R|%s|%S|%T|%u|%U|%V|%w|%W|%x|%X|%y|%Y"),
        ("-d", "2021-07-04 05:06:07", "+%z|%:z|%::z|%:::z|%Z|%%"),
        ("-d", "2021-03-04", "+%-d|%_d|%0e|%-e|%^a|%#a|%^B|%#Z|%^p|%#p|%10Y|%_10Y|%-10Y|%5a|%05a|%-j|%_3S|%Q|%"),
        ("-d", "2021-03-04", "+%:Z|%E|%Oy|%Ey|%+Y|%+6Y|%s%N|%12N|%-N"),
        ("-d", "2021-01-01", "+%G-%V-%U-%W"), ("-d", "2020-12-31", "+%G-%V-%U-%W"), ("-d", "2021-01-03", "+%G-%V-%U-%W-%g"),
        ("-d", "2027-01-01", "+%G-%V-%U-%W-%j"), ("-d", "2026-12-28", "+%G %V %u"),
        ("-d", "2021-03-04 05:06:07.5", "-R"), ("-d", "2021-03-04 05:06:07.5", "-I"), ("-d", "2021-03-04 05:06:07.5", "-Iseconds"),
        ("-d", "2021-03-04 05:06:07.5", "-Ins"), ("-d", "2021-03-04 05:06:07.5", "-Ihours"), ("-d", "2021-03-04 05:06:07.5", "-Imin"),
        ("-d", "2021-03-04 05:06:07.5", "--rfc-3339=ns"), ("-d", "2021-03-04 05:06:07.5", "--rfc-3339=se"),
        ("-d", "2021-03-04 05:06:07.5", "--rfc-3339=date"), ("--rfc-3339=x",), ("-Ifoo",), ("-I", "foo"),
        ("-R", "-I"), ("+%Y", "+%m"), ("-d", "x", "-f", "y"), ("xyz",), ("13010000",), ("-r", "nosuch"), ("-f", "nosuch"),
        ("-d", "@0", "-d", "@1"), ("-d", "@0", "+%s", "extra"), ("-d",), ("-d", "@0", "+"), ("-r", "a", "-d", "@0"),
        ("-f", "dates", "+%F %T %Z"), ("-f", "-", "+%s"), ("-r", "dir", "+%Y"),
        ("0102030405.06",), ("010203042021",), ("-s", "2021-01-01"), ("-s", "bad"),
        *[("-d", d, "+%Y-%m-%d %H:%M:%S.%N %Z %z %a") for d in [
            "2021-03-04 friday", "2021-03-04 next friday", "2021-03-05 next friday", "2021-01-31 1 month",
            "2021-03-13 12:00 1 day", "2021-03-13 12:00 24 hours", "2021-03-04 05:06:07 2 days ago", "2021-03-04 -2 days",
            "2021-03-04 +2 weeks", "2021-03-04 next month", "2021-03-04 last year", "2021-03-04 3 hours ago", "Mar 4 2021",
            "4 Mar 2021", "March 4, 2021 10:30", "2021-03-04T05:06:07Z", "2021-03-04 05:06 UTC", "2021-03-04 05:06 +0200",
            "2021-03-04 05:06:07.25 -05:30", "2021-03-04 5pm", "2021-03-04 12am", "2021-03-04 12:30pm", "20210304",
            "2021-03-04 0506", "@-1", "@-1.5", "3/4/2021", "3/4/21", "2021-03-04 EST", "2021-03-04 05:06 PDT",
            "2021-03-04 fortnight", "2021-03-04 1 week ago", "2021-03-14 02:30", "2021-11-07 01:30", "2021-03-28 02:30",
            "2021-10-31 02:30", "2021-03-04 sec", "2021-03-04 tomorrow", "2021-03-04 noon", "2021-02-29", "2020-02-29",
            "2021-13-01", "1970-01-01 00:00 UTC", "2021-03-04 25:00", "2021-03-04 24:00", "2021-03-04 4 days 3 hours ago",
            "  2021-03-04  ", "2021-03-04 Thursday", "Thu Mar  4 05:06:07 EST 2021", "2021-03-04 last friday",
            "2021-03-04 10:00:00,5", "1969-12-31 23:59:59 UTC", "2038-01-19 03:14:08 UTC", "1900-01-01 UTC",
        ]],
    ]],
    "sleep": [C(*a) for a in [
        (), ("x", "y"), ("1x",), ("0.01", "0.01"), (".01",), ("1e-2",), ("-1",), ("0x1p-6",), ("0.1s",), ("0.001m",),
        ("0", "1m2"), ("--",), ("--", "0"), ("1", "--x"), ("0.0001h",), ("0d",), ("nan",), ("1e",), ("0.02", "x", "0.01"),
    ]],
    "nproc": [C(*a) for a in [
        (), ("--all",), ("--ignore=1",), ("--ignore", "1"), ("--ignore=0",), ("--ignore=1000",), ("--ignore=",), ("--ignore=x",),
        ("--ignore=-1",), ("--ignore=+1",), ("--ignore= 1",), ("--ignore=1x",), ("--ignore=99999999999999999999",),
        ("--ignore",), ("--all", "--ignore=2"), ("--ign=1",), ("--al",), ("extra",), ("--", "extra"), ("-x",), ("--bogus",),
        ("--all=1",),
    ]] + [C(env={"OMP_NUM_THREADS": v}) for v in [
        "3", "3,4", "x", "", "0", "-1", "5x", " 5 ", "5 ,6", ",5", "+5", "99999999999999999999", "1,", "\t7", "7\t", "2 3",
    ]] + [C(env={"OMP_THREAD_LIMIT": v}) for v in ["1", "2", "0", "x", "99999999999999999999", " 3"]] + [
        C(env={"OMP_NUM_THREADS": "5", "OMP_THREAD_LIMIT": "2"}), C("--all", env={"OMP_NUM_THREADS": "1"}),
        C("--ignore=1", env={"OMP_NUM_THREADS": "4"}), C("--ignore=9", env={"OMP_NUM_THREADS": "4"}),
    ],
    "ls": [C(*a) for a in [
        (), ("-a",), ("-A",), ("-l",), ("-la", "tree"), ("tree",), ("-R", "tree"), ("-R",), ("-d", "tree"), ("-ld", "tree", "dir"),
        ("-1",), ("-C",), ("-x",), ("-m",), ("-w", "40", "-C"), ("-w", "0", "-m"), ("-l", "link", "dlink", "dangling"),
        ("-lL", "link", "dlink"), ("dlink",), ("-l", "dlink"), ("-F",), ("-F", "tree", "dlink"), ("-p",), ("--file-type",),
        ("-lF", "link", "dlink", "exec", "tree"), ("-r",), ("-t",), ("-tr",), ("-S",), ("-Sr",), ("-X",), ("-U", "tree"),
        ("-f", "tree"), ("-s",), ("-sh",), ("-lh",), ("-ln", "tree"), ("-lg", "tree"), ("-lo", "tree"), ("-lG", "tree"),
        ("--full-time", "a", "recent"), ("--time-style=long-iso", "-l", "a"), ("--time-style=iso", "-l", "a", "recent"),
        ("--time-style=bad", "-l"), ("-lu", "a"), ("missing", "a"), ("missing",), ("a", "tree", "b"),
        ("--group-directories-first",), ("-lR", "tree"), ("-R", "tree/"), ("-l", "odd name\\x"), ("--sort=size",),
        ("--sort=bad",), ("-w", "x"), ("--indicator-style=slash",), ("-xw", "30", "tree", "dir"), ("-m", "tree"),
        ("-ltr", "tree"), ("-l", "--si", "big", "long"), ("-1s", "tree/sub"), ("-C", "-s"), ("-Cw", "100", "-F"),
        ("-xw", "200"), ("-Cw", "20"), ("-ls", "tree"), ("-lh", "big", "long", "nums", "a"), ("-dF", "tree", "dlink", "exec"),
        ("-L", "dangling"), ("-L", "-l", "dangling", "a"), ("-H", "dlink"), ("-ld", "dlink"), ("-aR", "tree"),
        ("-AF", "tree"), ("--color=never", "tree"), ("-X", "tree/sub", "tree"), ("-l", "emptydir"), ("emptydir", "a"),
        ("-st", "tree"), ("--sort=extension", "-r"), ("-mF", "-w", "50"), ("-CF", "tree/sub"), ("-dl", "."),
    ]] + [C("-C", env={"COLUMNS": "60"}), C("-x", env={"COLUMNS": "45"}), C("-l", env={"COLUMNS": "10"})],
}

# per utility: arguments for the streaming case; "IN" is the input file
STREAM = {
    "cat": [["IN"], ["-n", "IN"], ["MANY"]],
    "head": [["-n", "-10", "IN"], ["-c", "-1000", "IN"], ["MANY"]],
    "wc": [["IN"], ["-l", "IN"], ["MANY"]],
    "tr": [["a-z", "A-Z", "<IN"], ["-d", "a-e", "<IN"], ["-s", " ", "<IN"]],
    "cut": [["-d", " ", "-f", "2,4", "IN"], ["-b", "1-10", "IN"], ["-b", "1-3", "MANY"]],
    "uniq": [["IN"], ["-c", "IN"]],
    "grep": [["alpha", "IN"], ["-c", "-E", "(alpha|beta) gamma", "IN"], ["-v", "x", "IN"], ["-ow", "[a-z]*a", "IN"],
             ["-ci", "ZETA", "IN"], ["-c", "-F", "-e", "tab", "-e", "lead", "IN"]],
    "tee": [["out", "<IN"]],
    "seq": [["SEQ"], ["0", "0.25", "SEQ"]],
    "comm": [["SORTED", "SORTED2"]],
    "cksum": [["IN"], ["MANY"]],
    "md5sum": [["IN"]],
    "sha1sum": [["IN"]],
    "sha256sum": [["IN"]],
    "sha512sum": [["IN"]],
    "od": [["IN"], ["-tx1z", "IN"], ["MANY"]],
    "sort": [["IN"], ["-S", "16M", "IN"], ["-S", "16M", "-k2,2", "-n", "IN"], ["MANY"]],
    "tail": [["IN"], ["-c", "1000", "IN"], ["-n", "+5", "IN"], ["MANY"]],
    # MANY: small files as operands, 500 for 1 MB, 300 per MB of the size
    # TREE: a fresh tree of 1000 files per MB of the size, in directories of 100
    "du": [["-s", "TREE"], ["-a", "TREE"]],
    "date": [["-f", "DATES", "+%s"]],
    "ls": [["-R", "TREE"], ["-lR", "TREE"]],
    "rm": [["-r", "TREE"]],
    "cp": [["-r", "TREE", "COPY"]],
}


def make_big_tree(path, files):
    """files small files, 100 to a directory, directories 10 to a parent"""
    os.mkdir(path)
    for i in range(files):
        d = os.path.join(path, f"d{i // 1000}", f"e{i // 100 % 10}")
        if i % 100 == 0:
            os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, f"file{i}"), "wb") as f:
            f.write(b"x" * (i % 700))


def run(prog, name, case, cwd):
    env = {"LC_ALL": "C", "PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    env.update(case.env)
    stdin = case.stdin if case.stdin is not None else open(os.path.join(cwd, "a"), "rb").read()
    if case.pre:
        case.pre(cwd)
    started = time.time()
    p = subprocess.run([name] + case.args, executable=prog, cwd=cwd, input=stdin,
                       capture_output=True, env=env, timeout=60)
    outs = {}
    for o in case.outs:
        path = os.path.join(cwd, o)
        outs[o] = open(path, "rb").read() if os.path.exists(path) else None
    if case.tree:
        outs["(tree)"] = snapshot(cwd, started)
    return p.returncode, p.stdout, p.stderr, outs


def setup(dirpath, files):
    for name, data in files.items():
        with open(os.path.join(dirpath, name), "wb") as f:
            f.write(data)
    os.mkdir(os.path.join(dirpath, "dir"))
    make_tree(dirpath)


def show(b):
    s = repr(b[:300])
    return s + (f" ... ({len(b)} bytes)" if len(b) > 300 else "")


def check(util, bindir, files):
    fails = 0
    known = 0
    for case in CASES.get(util, []):
        got = []
        for prog in (os.path.join(GNU, util), os.path.join(bindir, util)):
            with tempfile.TemporaryDirectory() as d:
                setup(d, files)
                got.append(run(prog, util, case, d))
        if got[0] != got[1] and case.known:
            known += 1
            print(f"KNOWN {util} {' '.join(case.args)}: {case.known}")
            continue
        if got[0] == got[1] and case.known:
            print(f"NOTE {util} {' '.join(case.args)}: agrees now; drop known=")
        if got[0] != got[1]:
            fails += 1
            print(f"FAIL {util} {' '.join(case.args)}")
            for what, i in (("status", 0), ("stdout", 1), ("stderr", 2), ("files", 3)):
                if got[0][i] != got[1][i]:
                    g, h = got[0][i], got[1][i]
                    if i == 3 and "(tree)" in g and "(tree)" in h:
                        a, b = set(g.pop("(tree)")), set(h.pop("(tree)"))
                        g["(tree) only GNU"], h["(tree) only hp"] = sorted(a - b), sorted(b - a)
                    print(f"  {what}: GNU {show(g) if isinstance(g, bytes) else g}")
                    print(f"  {what}:  hp {show(h) if isinstance(h, bytes) else h}")
    n = len(CASES.get(util, []))
    if n == 0 and util not in STREAM:  # "0/0 cases agree" is not a pass
        print(f"FAIL {util}: no cases and no streaming runs: nothing was compared")
        return fails + 1
    print(f"{util}: {n - fails - known}/{n} cases agree" + (f", {known} known to differ" if known else ""))
    return fails


def measure(peak, prog, name, args, cwd):
    """wall seconds and peak RSS in MB of one run, output to /dev/null"""
    env = {"LC_ALL": "C", "PATH": os.environ.get("PATH", "/usr/bin:/bin")}
    out = os.path.join(cwd, ".peak")
    with open(os.devnull, "wb") as null:
        t = time.perf_counter()
        src = [a[1:] for a in args if a.startswith("<")]
        args = [a for a in args if not a.startswith("<")]
        stdin = open(src[0], "rb") if src else subprocess.DEVNULL
        subprocess.run([peak, out, prog, name] + args, cwd=cwd, stdin=stdin,
                       stdout=null, stderr=null, env=env)
        if src:
            stdin.close()
        dt = time.perf_counter() - t
    with open(out) as f:
        return dt, int(f.read()) / 1024.0


def stream(util, bindir, mb, rng, report, peak):
    """the runs whose memory grows with the input where GNU's doesn't"""
    return sum(stream_one(util, bindir, mb, rng, report, peak, args) for args in STREAM.get(util, []))


def stream_one(util, bindir, mb, rng, report, peak, args):
    with tempfile.TemporaryDirectory() as d:
        line = text(rng, 2000)
        row = [util]
        for size in (1, mb):
            path = os.path.join(d, f"in{size}")
            with open(path, "wb") as f:
                for _ in range(size * 1024 * 1024 // len(line) + 1):
                    f.write(line)
            a = [x.replace("IN", path) if x in ("IN", "<IN") else str(size * 150000) if x == "SEQ" else x for x in args]
            tree = "TREE" in args
            if "MANY" in args:
                many = os.path.join(d, f"many{size}")
                os.mkdir(many)
                names = []
                for i in range(500 if size == 1 else size * 300):
                    names.append(os.path.join(many, f"f{i}"))
                    with open(names[-1], "wb") as f:
                        f.write(line[: 40 + i % 300])
                i = a.index("MANY")
                a = a[:i] + names + a[i + 1:]
            if "DATES" in args:  # date strings, one per line
                dpath = os.path.join(d, f"dates{size}")
                with open(dpath, "w") as f:
                    n = 0
                    while n < size * 1024 * 1024:
                        i = n // 40
                        ln = f"2021-{i % 12 + 1:02d}-{i % 28 + 1:02d} {i % 24:02d}:{i % 60:02d}:07 +{i % 9} days\n"
                        f.write(ln)
                        n += len(ln)
                a = [dpath if x == "DATES" else x for x in a]
            if "SORTED" in args:
                # two sorted inputs that share about half their lines
                lines = sorted(set(f"{i * 7919 % 1000003:07d} line\n" for i in range(size * 50000)))
                for name, part in (("SORTED", lines[0::2] + lines[1::4]), ("SORTED2", lines[0::2] + lines[3::4])):
                    with open(os.path.join(d, name), "w") as f:
                        f.writelines(sorted(part))
            for prog in (os.path.join(GNU, util), os.path.join(bindir, util)):
                if tree:
                    for t in ("TREE", "COPY"):
                        shutil.rmtree(os.path.join(d, t), ignore_errors=True)
                    make_big_tree(os.path.join(d, "TREE"), size * 1000)
                row.append(measure(peak, prog, util, a, d))
            os.unlink(path)
            shutil.rmtree(os.path.join(d, f"many{size}"), ignore_errors=True)
            for t in ("TREE", "COPY"):
                shutil.rmtree(os.path.join(d, t), ignore_errors=True)
        (_, g1), (_, h1), (gt, g2), (ht, h2) = row[1:]
        grows = h2 > 2 * h1 + 8
        gnu_grows = g2 > g1 + 8 # GNU grew too (a buffer filled), if less
        note = ""
        if grows and not gnu_grows:
            note = "   GROWS (GNU's doesn't)"
        elif h2 > 2 * g2 + 8:
            note = f"   {h2 / g2:.1f}x GNU's peak"
        report.append(f"{util:6} {' '.join(args):18} GNU {gt:6.2f}s  hp {ht:6.2f}s  "
                      f"peak MB GNU {g1:5.1f} -> {g2:6.1f}   hp {h1:5.1f} -> {h2:6.1f}" + note)
        return 1 if grows and not gnu_grows else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-b", "--bin", default=os.path.join(os.path.dirname(__file__), "bin"))
    ap.add_argument("-s", "--size", type=int, default=64, help="MB for the large streaming input")
    ap.add_argument("utils", nargs="*")
    o = ap.parse_args()
    utils = o.utils or sorted(set(CASES) | set(STREAM))
    rng = random.Random(29)
    files = fixtures(rng)
    fails = 0
    report = []
    tmp = tempfile.mkdtemp()
    peak = os.path.join(tmp, "peak")
    subprocess.run(["cc", "-O2", "-o", peak, os.path.join(os.path.dirname(os.path.abspath(__file__)), "peak.c")],
                   check=True)
    for u in utils:
        if not os.path.exists(os.path.join(o.bin, u)):
            print(f"{u}: not built in {o.bin}")
            fails += 1
            continue
        fails += check(u, o.bin, files)
        grew = stream(u, o.bin, o.size, rng, report, peak)
        if grew:  # a streaming tool that holds its input is a failure (it was only a note)
            print(f"FAIL {u}: memory grows with the input in {grew} streaming run(s) (GROWS below)")
            fails += grew
    if report:
        print(f"\nstreaming, 1 MB -> {o.size} MB (time for the large input):")
        print("\n".join(report))
    shutil.rmtree(tmp)
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
