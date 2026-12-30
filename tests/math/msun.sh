#!/bin/sh
# sh tests/math/msun.sh DIR: downloads FreeBSD's msun (the C library lib/math.gx
# is ported from) into DIR, builds it with every public function prefixed bsd_
# and without fused multiply-adds, and builds DIR/ref from tests/math/ref.c.
# Needs curl and gcc. tests/math.sh -u uses it to bless tests/math/golden.
set -eu
dir=${1:?usage: msun.sh DIR}
here=$(cd "$(dirname "$0")" && pwd)
base=https://raw.githubusercontent.com/freebsd/freebsd-src/main/lib/msun/src
mkdir -p "$dir/shim/machine" "$dir/obj"
cd "$dir"
for f in e_exp s_expm1 e_log e_log2 e_log10 s_log1p e_pow s_cbrt e_hypot k_exp \
	e_rem_pio2 k_rem_pio2 k_sin k_cos k_tan s_sin s_cos s_tan e_asin e_acos \
	s_atan e_atan2 e_sinh e_cosh s_tanh s_asinh e_acosh e_atanh; do
	[ -f $f.c ] || curl -sS -f -m 30 -O $base/$f.c
done
for f in math_private.h k_log.h; do
	[ -f $f ] || curl -sS -f -m 30 -O $base/$f
done
printf '#include <endian.h>\n' > shim/machine/endian.h
{
	cat <<'EOF'
#define _GNU_SOURCE 1
#include <stdint.h>
#include <sys/types.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <signal.h>
#define __weak_reference(a,b)
#define __FBSDID(x)
#define __inline inline
#define __CONCAT1(a,b) a##b
#define __CONCAT(a,b) __CONCAT1(a,b)
typedef double __double_t;
typedef float __float_t;
EOF
	for n in sin cos tan asin acos atan atan2 exp expm1 log log2 log10 log1p pow \
		cbrt hypot sinh cosh tanh asinh acosh atanh; do
		echo "#define $n bsd_$n"
	done
	for n in sin cos tan asin acos atan exp expm1 log log2 log10 log1p cbrt sinh \
		cosh tanh asinh acosh atanh; do
		echo "double bsd_$n(double);"
	done
	echo "double bsd_atan2(double,double); double bsd_pow(double,double); double bsd_hypot(double,double);"
} > shim/pre.h
for f in *.c; do
	gcc -std=gnu11 -O2 -ffp-contract=off -fno-builtin -w -include shim/pre.h -Ishim -I. -c "$f" -o "obj/${f%.c}.o"
done
ar rcs libbsd.a obj/*.o
gcc -O2 -ffp-contract=off -o ref "$here/ref.c" libbsd.a -lm
echo "msun: $dir/ref built"
