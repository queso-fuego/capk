/* What the tests share. CHECK counts, and says what failed and where; the test goes on. NEED
 * is a CHECK that what follows depends on: if it fails, `stopped` is set, and until that is 0
 * again nothing more is checked, as it would only fail too.
 * #define TEST, the test's name (a string), before including this. */
#ifndef CHECK_H
#define CHECK_H
#include <stdio.h>
#include <stdlib.h>

static int fails, checks, stopped;

#define CHECK_OR(then, cond, ...) do { if (stopped) break; checks++; \
    if (!(cond)) { fails++; printf("FAIL %s: ", TEST); printf(__VA_ARGS__); \
        printf("  (%s:%d)\n", __FILE__, __LINE__); then; } } while (0)
#define CHECK(...) CHECK_OR((void)0, __VA_ARGS__)
#define NEED(...) CHECK_OR(stopped = 1, __VA_ARGS__)

static inline void write_file(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(d, 1, n, f) != n || fclose(f)) { perror(path); exit(1); }
}

#endif
