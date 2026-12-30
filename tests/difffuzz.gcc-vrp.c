/* gcc 14.2.1: cc -O2 prints -0x0p+0; expected -0x0.03739a252b281p-1022
 * (-O0, -O1, -O3 and clang -O2 agree on the latter; -fno-tree-vrp hides it).
 * v is never assigned at run time (tick(0) % 3 == 0). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
__attribute__((noinline, cold)) static _Noreturn void gxr_panic(int line, const char *msg) { exit(2); }
static inline int64_t gxr_mod_i64(int64_t a, int64_t b, int line)
{
	if (b == 0)
		gxr_panic(line, 0);
	if (b == -1 && a == INT64_MIN)
		gxr_panic(line, 0);
	return (int64_t)(a % b);
}
typedef struct { int64_t f_log; } gxs_St;
static inline int64_t gx_tick(gxs_St *v_s, int64_t const v_v) { return v_v; }
static inline void gx_main(void)
{
	gxs_St v_st = (gxs_St){ .f_log = 0 };
	double v_v2 = -3e-310;
	if (gxr_mod_i64(gx_tick(&v_st, 0), 3, 45) != 0) {
		if (gxr_mod_i64(gx_tick(&v_st, 1), 3, 46) == 0) {
			v_v2 = 0.0 / v_v2;
		}
	}
	double const gxt_11 = 1.0 / v_v2;
	if (gxt_11 * 9 < 65535) {
		{
			if (gxr_mod_i64(5, 3, 64) != 0) {
				fprintf(stderr,"%a\n",v_v2); 
			}
		}
	}
}
int main(void) { gx_main(); return 0; }