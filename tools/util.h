/* What the build tools share: giving up with a message, whole files, and a buffer that grows,
 * written little-endian. #define TOOL, the tool's name, before including this. */
#ifndef UTIL_H
#define UTIL_H
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline void die(const char *m, const char *a)            /* a: what it is about, or NULL */
{
    fprintf(stderr, TOOL ": %s%s\n", m, a ? a : "");
    exit(1);
}

static inline void die_file(const char *what, const char *path)
{
    fprintf(stderr, TOOL ": cannot %s %s: %s\n", what, path, strerror(errno));
    exit(1);
}

/* all of a file, malloc'd, with a 0 after it */
static inline uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) die_file("read", path);
    long n = ftell(f);
    rewind(f);
    uint8_t *d = n < 0 ? NULL : malloc((size_t)n + 1);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) die_file("read", path);
    fclose(f);
    d[n] = 0;
    *size = (size_t)n;
    return d;
}

static inline void write_file(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(d, 1, n, f) != n || fclose(f)) die_file("write", path);
}

typedef struct { uint8_t *p; size_t n, cap; } buf;             /* all 0 at first */

static inline void put(buf *b, const void *d, size_t n)
{
    if (!n) return;
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        if (!(b->p = realloc(b->p, b->cap))) die("out of memory", NULL);
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static inline void put_le(buf *b, uint64_t v, int n)
{
    uint8_t t[8];
    for (int i = 0; i < n; i++) t[i] = (uint8_t)(v >> 8 * i);
    put(b, t, (size_t)n);
}
static inline void put8(buf *b, uint32_t v)  { put_le(b, v, 1); }
static inline void put16(buf *b, uint32_t v) { put_le(b, v, 2); }
static inline void put32(buf *b, uint32_t v) { put_le(b, v, 4); }
static inline void put64(buf *b, uint64_t v) { put_le(b, v, 8); }
static inline void put_zeros(buf *b, size_t n) { while (n--) put8(b, 0); }
static inline void set32(buf *b, size_t at, uint32_t v)         /* over what was put there */
{
    for (int i = 0; i < 4; i++) b->p[at + (size_t)i] = (uint8_t)(v >> 8 * i);
}

#endif
