/* Host-side test of runtime/m4a.c under ASan/UBSan: `m4a_test IN.aac OUT.m4a` makes one; without
 * arguments, what must not make a file, or only of its whole frames. The Makefile compares the sound of
 * those it makes, decoded, with that of the stream. */
#define TEST "m4a"
#include "check.h"
#include "../runtime/capk.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }

static int make(const char *in, const char *out)
{
    return capk_encode_m4a(open(in, O_RDONLY), open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600));
}
static void put_file(const char *name, const void *d, size_t n)
{
    int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && write(fd, d, n) == (ssize_t)n, "cannot write %s", name);
    close(fd);
}
static long size_of(const char *name)
{
    int fd = open(name, O_RDONLY);
    long n = (long)lseek(fd, 0, SEEK_END);
    close(fd);
    return n;
}

int main(int argc, char **argv)
{
    if (argc == 3) return make(argv[1], argv[2]) != 0;
    if (argc != 2 || chdir(argv[1])) return 2;
    uint8_t d[400] = { 0 };
    for (int i = 0; i < 4; i++) {                       /* four frames of 100 bytes, 48 kHz, mono */
        uint8_t h[7] = { 0xff, 0xf1, 1 << 6 | 3 << 2, 1 << 6, 100 >> 3, (100 & 7) << 5 | 0x1f, 0xfc };
        memcpy(d + 100 * i, h, 7);
        memset(d + 100 * i + 7, i + 1, 93);
    }
    put_file("a.aac", d, 400);
    CHECK(!make("a.aac", "a.m4a"), "four frames make no file");
    long whole = size_of("a.m4a");
    for (size_t n = 0; n < 400; n++) {                  /* cut off anywhere */
        put_file("b.aac", d, n);
        CHECK(!make("b.aac", "b.m4a") == (n >= 100), "%zu bytes", n);
        if (n >= 100) CHECK(size_of("b.m4a") == whole - (long)(4 - n / 100) * 97, "%zu bytes: not its whole frames", n);
    }
    d[200] = 0;                                         /* no frame there */
    put_file("b.aac", d, 400);
    CHECK(!make("b.aac", "b.m4a") && size_of("b.m4a") == whole - 2 * 97, "it does not end at what is no frame");
    CHECK(make("none.aac", "b.m4a"), "a file made of none");
    if (!fails) printf("ok   m4a: cut off anywhere, %d checks\n", checks);
    return fails != 0;
}
