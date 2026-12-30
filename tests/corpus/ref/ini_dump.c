/* ini_dump: a driver for the original inih (tests/corpus/SOURCES: ini.c and
 * ini.h, fetched by tests/corpus/fetch.sh), the oracle of tests/corpus/inih.sh.
 * It parses the bytes of a file with ini_parse_string_length and prints what
 * tests/corpus/inih/unittest.gx's "dump" mode prints for the port: the dumper
 * of inih's own tests/unittest.c, then "e=ERROR user=USER". Built with the
 * flags of a configuration (-DINI_MAX_LINE=20 ...). "bench N FILE" is the
 * benchmark (make compare): the text parsed N times, the handler only
 * counting. The driver is this project's; it only calls inih's API. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ini.h"

static int User;
static char Prev_section[50];

#if INI_HANDLER_LINENO
static int dumper(void* user, const char* section, const char* name, const char* value, int lineno)
#else
static int dumper(void* user, const char* section, const char* name, const char* value)
#endif
{
    User = *((int*)user);
    if (!name || strcmp(section, Prev_section)) {
        printf("... [%s]\n", section);
        strncpy(Prev_section, section, sizeof(Prev_section));
        Prev_section[sizeof(Prev_section) - 1] = '\0';
    }
    if (!name) {
        return 1;
    }
#if INI_HANDLER_LINENO
    printf("... %s%s%s;  line %d\n", name, value ? "=" : "", value ? value : "", lineno);
#else
    printf("... %s%s%s;\n", name, value ? "=" : "", value ? value : "");
#endif
    if (!value) {
        return 1;
    }
    return strcmp(name, "user") == 0 && strcmp(value, "parse_error") == 0 ? 0 : 1;
}

static unsigned long long Calls, Bytes;

#if INI_HANDLER_LINENO
static int counter(void* user, const char* section, const char* name, const char* value, int lineno)
#else
static int counter(void* user, const char* section, const char* name, const char* value)
#endif
{
    (void)user;
#if INI_HANDLER_LINENO
    (void)lineno;
#endif
    Calls++;
    Bytes += strlen(section) + (name ? strlen(name) : 0) + (value ? strlen(value) : 0);
    return 1;
}

int main(int argc, char** argv)
{
    static int u = 100;
    FILE* f;
    char* buf;
    long n;
    int e = 0;
    int times = argc == 4 && !strcmp(argv[1], "bench") ? atoi(argv[2]) : 0;

    if ((argc != 2 && argc != 4) || !(f = fopen(argv[argc - 1], "rb"))) {
        fprintf(stderr, "usage: ini_dump FILE | ini_dump bench N FILE\n");
        return 2;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = malloc(n + 1);
    if (fread(buf, 1, n, f) != (size_t)n) return 2;
    fclose(f);
    if (argc == 4) {
        while (times-- > 0)
            e = ini_parse_string_length(buf, (size_t)n, counter, &u);
        printf("calls=%llu bytes=%llu e=%d\n", Calls, Bytes, e);
        return 0;
    }
    e = ini_parse_string_length(buf, (size_t)n, dumper, &u);
    printf("e=%d user=%d\n", e, User);
    return 0;
}
