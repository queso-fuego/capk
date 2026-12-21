/* Host-side test of runtime/mp4.c under ASan/UBSan: `mp4_test IN.aac OUT.m4a` makes one; without
 * arguments, what must not make a file, or only of its whole frames. `mp4_test film IN.h264 IN.aac OUT.mp4
 * TURN LATE [CUT]` makes a film as film.c does, with the sound LATE ms after the pictures and its clock slow
 * by 1 in 1000, cut off CUT bytes before its end, as when the app was ended, or for a CUT below 0 with a
 * phone that is full then. The Makefile compares what is decoded with what went in. */
#define TEST "mp4"
#include "check.h"
#include "../runtime/capk.h"
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/resource.h>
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

static uint8_t *get_file(const char *name, size_t *n)
{
    int fd = open(name, O_RDONLY);
    *n = (size_t)lseek(fd, 0, SEEK_END);
    uint8_t *d = malloc(*n + 1);
    if (fd < 0 || pread(fd, d, *n, 0) != (ssize_t)*n) { perror(name); exit(2); }
    close(fd);
    return d;
}
static void put_line(int file, int index, const uint8_t *d, size_t n, uint32_t kind, int64_t us)
{
    capk__film_line l = { (uint32_t)n, kind, us };
    if (write(file, d, n) != (ssize_t)n || write(index, &l, sizeof l) != sizeof l) exit(2);
}

/* the pictures each begin with a delimiter (x264's aud=1), and are 1/30 s apart; one is missing, as when a
   camera drops it */
static int film(char **v, int turn, int late, long cut)
{
    size_t np, ns, p = 0, s = 0;
    uint8_t *pics = get_file(v[0], &np), *aac = get_file(v[1], &ns), *units = malloc(np * 4 / 3 + 4);
    int file = open(v[2], O_RDWR | O_CREAT | O_TRUNC, 0600), index = open("index", O_RDWR | O_CREAT | O_TRUNC, 0600);
    capk__film_head h = { .magic = CAPK__FILM, .w = 640, .h = 360, .turn = turn, .rate = 48000, .channels = 1, .delay = 1024 };
    const int64_t t0 = 7000000000;
    if (capk__mp4_begin(file, 0) || capk__mp4_parameters(pics, np, &h) || write(index, &h, sizeof h) != sizeof h) return 1;
    for (int i = 0, k = 0; p < np || s < ns; ) {
        int64_t us = t0 + i * 1000000LL / 30 + (i > 50 ? 33333 : 0), heard = t0 + late * 1000 + (int64_t)(k * 1024 / 48e3 * 1e6 * 1.001);
        if (p < np && (us <= heard || s >= ns)) {
            size_t e = p + 4;
            while (e < np && !(e + 5 <= np && !memcmp(pics + e, "\0\0\0\1\x09", 5))) e++;
            int key = 0;
            for (size_t j = p; j + 4 < e; j++) key |= !pics[j] && !pics[j + 1] && pics[j + 2] == 1 && (pics[j + 3] & 31) == 5;
            put_line(file, index, units, capk__mp4_units(pics + p, e - p, units), key ? CAPK__KEY : CAPK__PICTURE, us);
            p = e;
            i++;
        } else {
            size_t all = (size_t)(aac[s + 3] & 3) << 11 | (size_t)aac[s + 4] << 3 | aac[s + 5] >> 5;
            put_line(file, index, aac + s + 7, all - 7, CAPK__SOUND, heard);
            s += all;
            k++;
        }
    }
    free(pics);
    free(aac);
    free(units);
    off_t end = lseek(file, 0, SEEK_END);
    if (cut > 0 && ftruncate(file, end - cut)) return 1;
    if (cut < 0) {
        struct rlimit full = { (rlim_t)end + 1000, (rlim_t)end + 1000 };
        signal(SIGXFSZ, SIG_IGN);
        if (setrlimit(RLIMIT_FSIZE, &full)) return 1;
    }
    return capk__mp4_film(file, index) != 0;
}

int main(int argc, char **argv)
{
    if (argc >= 7 && !strcmp(argv[1], "film")) return film(argv + 2, atoi(argv[5]), atoi(argv[6]), argc > 7 ? atol(argv[7]) : 0);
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
    if (!fails) printf("ok   mp4: cut off anywhere, %d checks\n", checks);
    return fails != 0;
}
