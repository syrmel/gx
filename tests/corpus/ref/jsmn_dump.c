/* jsmn_dump: a driver for the original jsmn (tests/corpus/SOURCES: jsmn.h,
 * fetched by tests/corpus/fetch.sh), the oracle of tests/corpus/jsmn.sh. It
 * prints what tests/corpus/jsmn/dump.gx prints for the port: the text parsed
 * once counting (tokens NULL), then with room for 0, 1, 2, 3, 5, 8 and 4096
 * tokens, each time the result, the parser's state and the tokens. Built with
 * the flags of a configuration (-DJSMN_STRICT, -DJSMN_PARENT_LINKS).
 * "bench N FILE" is the benchmark (make compare): the text parsed N times with
 * as many tokens as it needs, the tokens only summed. The driver is this
 * project's; it only calls jsmn's API. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jsmn.h"

static void show(const char *text, size_t len, unsigned room)
{
    jsmn_parser p;
    jsmntok_t *tokens = calloc(room ? room : 1, sizeof *tokens);
    unsigned i;
    int r;

    jsmn_init(&p);
    r = jsmn_parse(&p, text, len, tokens, room);
    printf("cap %u r %d pos %u next %u super %d\n", room, r, p.pos, p.toknext, p.toksuper);
    for (i = 0; i < p.toknext; i++) {
#ifdef JSMN_PARENT_LINKS
        printf("%u %d %d %d %d %d\n", i, tokens[i].type, tokens[i].start, tokens[i].end, tokens[i].size, tokens[i].parent);
#else
        printf("%u %d %d %d %d\n", i, tokens[i].type, tokens[i].start, tokens[i].end, tokens[i].size);
#endif
    }
    free(tokens);
}

static int bench(int times, const char *buf, size_t len)
{
    jsmn_parser p;
    jsmntok_t *tokens;
    long long sum = 0;
    int r, i, need;

    jsmn_init(&p);
    need = jsmn_parse(&p, buf, len, NULL, 0);
    if (need < 0) return 2;
    tokens = calloc(need ? need : 1, sizeof *tokens);
    r = 0;
    while (times-- > 0) {
        jsmn_init(&p);
        r = jsmn_parse(&p, buf, len, tokens, (unsigned)need);
        if (r < 0) return 2;
        for (i = 0; i < r; i++)
            sum += (long long)tokens[i].type + tokens[i].start + tokens[i].end + tokens[i].size;
    }
    printf("r %d sum %lld\n", r, sum);
    free(tokens);
    return 0;
}

int main(int argc, char **argv)
{
    static const unsigned rooms[] = {0, 1, 2, 3, 5, 8, 4096};
    jsmn_parser p;
    FILE *f;
    char *buf;
    long n;
    int r;
    size_t k;

    if ((argc != 2 && !(argc == 4 && !strcmp(argv[1], "bench"))) || !(f = fopen(argv[argc - 1], "rb"))) {
        fprintf(stderr, "usage: jsmn_dump FILE | jsmn_dump bench N FILE\n");
        return 2;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = malloc(n + 1);
    if (fread(buf, 1, n, f) != (size_t)n) return 2;
    buf[n] = 0;
    fclose(f);
    if (argc == 4)
        return bench(atoi(argv[2]), buf, (size_t)n);
    jsmn_init(&p);
    r = jsmn_parse(&p, buf, (size_t)n, NULL, 0);
    printf("count r %d pos %u next %u super %d\n", r, p.pos, p.toknext, p.toksuper);
    for (k = 0; k < sizeof rooms / sizeof *rooms; k++)
        show(buf, (size_t)n, rooms[k]);
    return 0;
}
