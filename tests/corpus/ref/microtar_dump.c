/* microtar_dump: a driver for the original microtar (tests/corpus/SOURCES:
 * src/microtar.c, fetched by tests/corpus/fetch.sh), the oracle of
 * tests/corpus/microtar.sh. It runs a script of operations and prints what
 * tests/corpus/microtar/dump.gx prints for the port: each operation's result,
 * the archive's state and the headers and data it gave. A header is zeroed
 * before the call that fills it, as the port starts one. The driver is this
 * project's; it only calls microtar's API. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "microtar.h"

#define FIELDS 9

static void hex(const void *p, size_t n)
{
    const unsigned char *b = p;
    size_t i;

    for (i = 0; i < n; i++)
        printf("%02x", b[i]);
}

static void show(const mtar_header_t *h)
{
    printf("h %u %u %u %u %u ", h->mode, h->owner, h->size, h->mtime, h->type);
    hex(h->name, strlen(h->name));
    printf(" ");
    hex(h->linkname, strlen(h->linkname));
    printf("\n");
}

static unsigned num(const char *s)
{
    return (unsigned)strtoul(s, NULL, 10);
}

static int digit(int c)
{
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

static unsigned char *unhex(const char *s, size_t *n)
{
    unsigned char *b;
    size_t i;

    *n = strlen(s) / 2;
    b = malloc(*n);
    for (i = 0; i < *n; i++)
        b[i] = (unsigned char)(digit(s[2 * i]) << 4 | digit(s[2 * i + 1]));
    return b;
}

/* bench write PATH N: an archive of N files of 100 bytes;
 * bench list PATH ROUNDS: ROUNDS times, every file's header and data read */
static int bench(int argc, char **argv)
{
    mtar_t t;
    mtar_header_t h;
    char name[32];
    unsigned char data[100];
    long i, n, files = 0, bytes = 0, sum = 0;
    int j, code;

    if (argc != 5 || (strcmp(argv[2], "write") && strcmp(argv[2], "list"))) {
        fprintf(stderr, "usage: microtar_dump bench write PATH N | bench list PATH ROUNDS\n");
        return 2;
    }
    n = atol(argv[4]);
    if (!strcmp(argv[2], "write")) {
        if (mtar_open(&t, argv[3], "w") != MTAR_ESUCCESS)
            return 1;
        for (i = 0; i < n; i++) {
            snprintf(name, sizeof name, "file%ld", i);
            for (j = 0; j < 100; j++)
                data[j] = (unsigned char)(i * 7 + j);
            if (mtar_write_file_header(&t, name, 100) || mtar_write_data(&t, data, 100))
                return 1;
        }
        if (mtar_finalize(&t))
            return 1;
        printf("files %ld pos %u\n", n, t.pos);
        mtar_close(&t);
        return 0;
    }
    for (i = 0; i < n; i++) {
        files = bytes = sum = 0;
        if (mtar_open(&t, argv[3], "r") != MTAR_ESUCCESS)
            return 1;
        for (;;) {
            code = mtar_read_header(&t, &h);
            if (code == MTAR_ENULLRECORD)
                break;
            if (code || h.size > sizeof data || mtar_read_data(&t, data, h.size) || mtar_next(&t))
                return 1;
            files++;
            bytes += h.size;
            sum += (long)strlen(h.name);
            for (j = 0; j < (int)h.size; j++)
                sum += data[j];
        }
        mtar_close(&t);
    }
    printf("files %ld bytes %ld sum %ld\n", files, bytes, sum);
    return 0;
}

int main(int argc, char **argv)
{
    mtar_t t;
    int open = 0;
    FILE *in;
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;

    if (argc > 2 && !strcmp(argv[1], "bench"))
        return bench(argc, argv);
    if (argc != 2 || !(in = fopen(argv[1], "rb"))) {
        fprintf(stderr, "usage: microtar_dump SCRIPT\n");
        return 2;
    }
    /* what the original printed stays printed if a sanitizer stops it */
    setvbuf(stdout, NULL, _IOLBF, 0);
    while ((len = getline(&line, &cap, in)) >= 0) {
        char *f[FIELDS], *rest = line;
        const char *op;
        mtar_header_t *h;
        void *data = NULL;
        size_t n = 0;
        int nf = 0, code, has_header = 0;

        if (len && line[len - 1] == '\n')
            line[--len] = 0;
        if (!len)
            continue;
        while (nf < FIELDS && rest)
            f[nf++] = strsep(&rest, "\t");
        op = f[0];
        if (!strcmp(op, "open")) {
            if (open)
                mtar_close(&t);
            code = mtar_open(&t, f[1], f[2]);
            open = code == MTAR_ESUCCESS;
            if (open)
                printf("open 0 success\n");
            else
                printf("open %d %s\n", code, mtar_strerror(code));
            continue;
        }
        if (!open) {
            printf("%s closed\n", op);
            continue;
        }
        h = calloc(1, sizeof *h);
        if (!strcmp(op, "close")) {
            code = mtar_close(&t);
        } else if (!strcmp(op, "header")) {
            code = mtar_read_header(&t, h);
            has_header = code == MTAR_ESUCCESS;
        } else if (!strcmp(op, "next")) {
            code = mtar_next(&t);
        } else if (!strcmp(op, "find")) {
            code = mtar_find(&t, f[1], h);
            has_header = code == MTAR_ESUCCESS;
        } else if (!strcmp(op, "rewind")) {
            code = mtar_rewind(&t);
        } else if (!strcmp(op, "seek")) {
            code = mtar_seek(&t, num(f[1]));
        } else if (!strcmp(op, "read")) {
            n = num(f[1]);
            data = malloc(n);
            code = mtar_read_data(&t, data, (unsigned)n);
        } else if (!strcmp(op, "wheader")) {
            h->mode = num(f[1]);
            h->owner = num(f[2]);
            h->size = num(f[3]);
            h->mtime = num(f[4]);
            h->type = num(f[5]);
            strcpy(h->name, f[6]);
            strcpy(h->linkname, f[7]);
            code = mtar_write_header(&t, h);
        } else if (!strcmp(op, "wfile")) {
            code = mtar_write_file_header(&t, f[1], num(f[2]));
        } else if (!strcmp(op, "wdir")) {
            code = mtar_write_dir_header(&t, f[1]);
        } else if (!strcmp(op, "wdata")) {
            data = unhex(f[1], &n);
            code = mtar_write_data(&t, data, (unsigned)n);
        } else if (!strcmp(op, "finalize")) {
            code = mtar_finalize(&t);
        } else {
            fprintf(stderr, "microtar_dump: unknown operation %s\n", op);
            return 2;
        }
        printf("%s %d %s %u %u %u\n", op, code, mtar_strerror(code), t.pos, t.remaining_data, t.last_header);
        if (has_header)
            show(h);
        if (!strcmp(op, "read") && code == MTAR_ESUCCESS) {
            printf("d ");
            hex(data, n);
            printf("\n");
        }
        if (!strcmp(op, "close"))
            open = 0;
        free(data);
        free(h);
    }
    if (open)
        mtar_close(&t);
    free(line);
    fclose(in);
    return 0;
}
