#!/bin/sh
# tests/cnames.sh (make check-cnames): names that are C's (keywords, libc
# functions, macros, types, the runtime's own) used as G names must still
# build and run: as a local, a parameter, a struct field, and all of those
# with a struct, an enum variant, a function and a method of the name. A
# name G itself refuses (a G keyword or builtin) is skipped for that part;
# a program gxc accepts must give C that builds with -Werror (gcc, and
# clang if there) and prints what the G says. Needs gcc.
# (sh tests/cnames.sh --one NAME DIR is the worker xargs starts per name.)
set -eu
bin=${GXC:-./gxc}
export GX_ROOT=${GX_ROOT:-$(pwd)}

if [ "${1:-}" = --one ]; then
	nm=$2 tmp=$3
	w=$tmp/$nm
	mkdir "$w"
	for part in all local param struct; do
		case $part in
		all)
			want='42
7
3
1'
			{
				echo "struct S_$nm { $nm int }"
				echo "struct T_$nm { $nm int }"
				echo "enum E_$nm { $nm, other }"
				echo "fn (s S_$nm) $nm() int { return s.$nm + 1 }"
				echo "fn param(x int, $nm int) int { return x + $nm }"
				echo "fn main() {"
				echo "	$nm := 40"
				echo "	println(\"\${$nm + 2}\")"
				echo "	s := S_$nm{$nm: 6}"
				echo "	println(\"\${s.$nm()}\")"
				echo "	println(\"\${param(1, 2)}\")"
				echo "	e := E_$nm.$nm"
				echo "	println(\"\${match e { E_$nm.$nm => 1, else => 2 }}\")"
				echo "}"
			} > "$w/prog.gx" ;;
		local)
			want=42
			printf 'fn main() {\n\t%s := 40\n\tprintln("${%s + 2}")\n}\n' "$nm" "$nm" > "$w/prog.gx" ;;
		param)
			want=3
			printf 'fn f(x int, %s int) int { return x + %s }\nfn main() { println("${f(1, 2)}") }\n' "$nm" "$nm" > "$w/prog.gx" ;;
		struct)
			want=6
			printf 'struct S { %s int }\nfn main() {\n\ts := S{%s: 6}\n\tprintln("${s.%s}")\n}\n' "$nm" "$nm" "$nm" > "$w/prog.gx" ;;
		esac
		"$bin" -o "$w/prog.c" "$w/prog.gx" 2> /dev/null || continue
		echo x >> "$tmp/tried"
		if ! cc -std=c11 -pedantic -Wall -Wextra -Werror -O0 -o "$w/prog" "$w/prog.c" -lpthread -lm 2> "$w/cerr"; then
			echo "FAIL: '$nm' as a G name ($part): the C doesn't build:"
			head -3 "$w/cerr"
			echo x >> "$tmp/fails"
			continue
		fi
		if command -v clang > /dev/null &&
			! clang -std=c11 -pedantic -Wall -Wextra -Werror -O0 -o "$w/progc" "$w/prog.c" -lpthread -lm 2> "$w/cerr"; then
			echo "FAIL: '$nm' as a G name ($part): clang: the C doesn't build:"
			head -3 "$w/cerr"
			echo x >> "$tmp/fails"
			continue
		fi
		got=$("$w/prog" 2>&1) || got="exit status $?"
		if [ "$got" != "$want" ]; then
			echo "FAIL: '$nm' as a G name ($part): printed '$got', want '$want'"
			echo x >> "$tmp/fails"
		fi
	done
	exit 0
fi

tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "cnames: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
names="auto break case char const continue default do double else enum extern float for goto if inline int long register
restrict return short signed sizeof static struct switch typedef union unsigned void volatile while _Bool _Complex _Atomic
_Alignas _Generic _Noreturn _Static_assert _Thread_local bool true false NULL EOF errno stdin stdout stderr main printf
puts malloc free calloc realloc memcpy memset strlen strcmp abs exit abort time clock sin cos sqrt pow floor read write
open close pipe fork wait kill signal select poll socket bind listen accept connect send recv stat environ optarg index
y0 y1 j0 j1 div ldiv assert offsetof size_t ssize_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t
uintptr_t intptr_t ptrdiff_t FILE INT_MAX UINT_MAX SIZE_MAX BUFSIZ RAND_MAX CHAR_BIT PATH_MAX SIGINT SIGTERM EINTR
EAGAIN pthread_t pthread_mutex_t jmp_buf setjmp longjmp va_list va_start va_end __func__ __FILE__ __LINE__ linux unix i386
gxr_main_task gxr_self_ gxr_panic gxr_arena gxr_str gxr_alloc gxr_global gxr_borrows gxr_timers gxs_Box gx_main
v_x s t p n i k m a b c d e f g h"
: > "$tmp/tried"
: > "$tmp/fails"
n=$(echo $names | wc -w)
echo $names | tr ' ' '\n' | xargs -P "$(nproc 2> /dev/null || echo 4)" -I{} sh "$0" --one {} "$tmp"
tried=$(wc -l < "$tmp/tried")
fail=$(wc -l < "$tmp/fails")
[ "$fail" = 0 ] || { echo "cnames: FAIL: $fail programs"; exit 1; }
echo "cnames: $n names, $tried programs built and ran"
