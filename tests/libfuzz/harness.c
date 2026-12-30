#define _POSIX_C_SOURCE 200809L
/* libFuzzer entry for a G program's fn target(data string): the program's C
 * is included (its static functions are in reach), main renamed. */
#define _DEFAULT_SOURCE 1 /* syscall(): the program's own feature macros come after these includes */
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>
#define main gx_program_main
#include GX_C
#undef main
int LLVMFuzzerInitialize(int *argc, char ***argv)
{
	setenv("GX_ABORT", "1", 1); /* a panic is a crash */
	gxr_argc = *argc;
	gxr_argv = *argv;
	return 0;
}
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	/* a G string's p[len] must be readable (SPEC 11, cview): copy and add a NUL */
	char *p = malloc(size + 1);
	memcpy(p, data, size);
	p[size] = '\0';
	gx_target((gxr_str){ p, size });
	free(p);
	return 0;
}
