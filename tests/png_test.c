/* Host test of tools/png.c under ASan/UBSan: write images, then read them back with a small
 * decoder (chunk CRCs, zlib with the fixed-Huffman blocks png.c writes, Adler-32, the four
 * row filters) and compare every pixel. */
#include "png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); fails++; return; } } while (0)

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t crc32(const uint8_t *d, size_t n)
{
    uint32_t crc = ~0u;
    while (n--) { crc ^= *d++; for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (0xedb88320u & -(crc & 1)); }
    return ~crc;
}

/* ---------------- inflate, fixed Huffman blocks only ---------------- */
typedef struct { const uint8_t *p; size_t n, pos; int bit; } bits;
static int getbit(bits *b)
{
    if (b->pos >= b->n) return -1;
    int v = b->p[b->pos] >> b->bit & 1;
    if (++b->bit == 8) { b->bit = 0; b->pos++; }
    return v;
}
static int getbits(bits *b, int n)            /* deflate's order: least significant first */
{
    int v = 0;
    for (int i = 0; i < n; i++) { int k = getbit(b); if (k < 0) return -1; v |= k << i; }
    return v;
}
static int gethuff(bits *b, int n, int v)     /* append n more code bits, most significant first */
{
    for (int i = 0; i < n; i++) { int k = getbit(b); if (k < 0) return -1; v = v << 1 | k; }
    return v;
}
static int fixed_symbol(bits *b)
{
    int v = gethuff(b, 7, 0);
    if (v < 0) return -1;
    if (v <= 0x17) return 256 + v;                       /* 7 bits: 256..279 */
    v = gethuff(b, 1, v);
    if (v < 0) return -1;
    if (v >= 0x30 && v <= 0xbf) return v - 0x30;         /* 8 bits: 0..143 */
    if (v >= 0xc0 && v <= 0xc7) return 280 + v - 0xc0;   /* 8 bits: 280..287 */
    v = gethuff(b, 1, v);
    if (v < 0) return -1;
    return v >= 0x190 && v <= 0x1ff ? 144 + v - 0x190 : -1;
}
static const int len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43,
    51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const int len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4,
    4, 4, 4, 5, 5, 5, 5, 0 };
static const int dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257,
    385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const int dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9,
    9, 10, 10, 11, 11, 12, 12, 13, 13 };

/* returns the number of bytes written to out, or -1 */
static long inflate_fixed(const uint8_t *in, size_t n, uint8_t *out, size_t cap)
{
    bits b = { in, n, 0, 0 };
    size_t o = 0;
    int final;
    do {
        final = getbit(&b);
        if (final < 0 || getbits(&b, 2) != 1) return -1;          /* only fixed blocks */
        for (;;) {
            int s = fixed_symbol(&b);
            if (s < 0 || s > 285) return -1;
            if (s < 256) { if (o == cap) return -1; out[o++] = (uint8_t)s; continue; }
            if (s == 256) break;
            int e = getbits(&b, len_extra[s - 257]);
            int d = gethuff(&b, 5, 0);
            if (e < 0 || d < 0 || d > 29) return -1;
            int len = len_base[s - 257] + e, de = getbits(&b, dist_extra[d]);
            if (de < 0) return -1;
            size_t dist = (size_t)(dist_base[d] + de);
            if (dist > o || dist > 32768 || o + (size_t)len > cap) return -1;
            for (int i = 0; i < len; i++, o++) out[o] = out[o - dist];
        }
    } while (!final);
    return (long)o;
}

/* ---------------- PNG ---------------- */
static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static void roundtrip(const char *name, const char *path, const uint32_t *px, int w, int h, int stride,
                      int alpha)
{
    if (png_write(path, px, w, h, stride, alpha)) { printf("FAIL %s: png_write\n", name); fails++; return; }
    FILE *f = fopen(path, "rb");
    CHECK(f, "%s: cannot reopen", name);
    static uint8_t file[1 << 22], idat[1 << 22], raw[1 << 22];
    size_t n = fread(file, 1, sizeof file, f);
    fclose(f);
    CHECK(n > 8 && !memcmp(file, "\x89PNG\r\n\x1a\n", 8), "%s: signature", name);
    size_t at = 8, nidat = 0;
    int got_ihdr = 0, got_iend = 0;
    while (at + 12 <= n && !got_iend) {
        uint32_t len = be32(file + at);
        CHECK(at + 12 + len <= n, "%s: chunk runs past the end", name);
        CHECK(crc32(file + at + 4, len + 4) == be32(file + at + 8 + len), "%s: bad CRC", name);
        const uint8_t *type = file + at + 4, *d = file + at + 8;
        if (!memcmp(type, "IHDR", 4)) {
            CHECK(len == 13 && (int)be32(d) == w && (int)be32(d + 4) == h && d[8] == 8
                  && d[9] == (alpha ? 6 : 2)
                  && !d[10] && !d[11] && !d[12], "%s: IHDR", name);
            got_ihdr = 1;
        } else if (!memcmp(type, "IDAT", 4)) {
            memcpy(idat + nidat, d, len); nidat += len;
        } else if (!memcmp(type, "IEND", 4)) {
            got_iend = 1;
        }
        at += 12 + len;
    }
    CHECK(got_ihdr && got_iend && at == n, "%s: chunks", name);
    CHECK(nidat >= 6 && idat[0] == 0x78 && (idat[0] * 256 + idat[1]) % 31 == 0, "%s: zlib header", name);
    int bpp = alpha ? 4 : 3;
    size_t row = (size_t)w * bpp;
    long got = inflate_fixed(idat + 2, nidat - 6, raw, sizeof raw);
    CHECK(got == (long)((row + 1) * (size_t)h), "%s: inflated %ld bytes, want %zu", name, got,
          (row + 1) * (size_t)h);
    uint32_t s1 = 1, s2 = 0;
    for (long i = 0; i < got; i++) { s1 = (s1 + raw[i]) % 65521; s2 = (s2 + s1) % 65521; }
    CHECK(be32(idat + nidat - 4) == (s2 << 16 | s1), "%s: Adler-32", name);

    /* unfilter in place and compare */
    for (int y = 0; y < h; y++) {
        uint8_t *r = raw + (size_t)y * (row + 1), *cur = r + 1, *up = y ? r - row : NULL; /* row above, unfiltered */
        CHECK(r[0] <= 4, "%s: row %d filter %d", name, y, r[0]);
        for (size_t i = 0; i < row; i++) {
            int a = i >= (size_t)bpp ? cur[i - bpp] : 0, b = up ? up[i] : 0;
            int c = up && i >= (size_t)bpp ? up[i - bpp] : 0;
            int pred = r[0] == 0 ? 0 : r[0] == 1 ? a : r[0] == 2 ? b : r[0] == 3 ? (a + b) / 2 : paeth(a, b, c);
            cur[i] = (uint8_t)(cur[i] + pred);
        }
        for (int x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * stride + x];
            for (int k = 0; k < bpp; k++)
                CHECK(cur[x * bpp + k] == (p >> 8 * k & 0xff), "%s: pixel %d,%d", name, x, y);
        }
    }
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "png_test.png";
    static uint32_t img[300 * 260];
    unsigned rng = 1;

    /* flat areas, gradients and noise, in a canvas wider than the image (stride) */
    for (int y = 0; y < 250; y++)
        for (int x = 0; x < 300; x++) {
            rng = rng * 1103515245u + 12345u;
            uint32_t v = x < 100 ? 0xff336699u
                       : x < 200 ? (uint32_t)(x * 3) | (uint32_t)y << 8 | (uint32_t)(x ^ y) << 16
                       : rng >> 8;
            img[y * 300 + x] = v | 0xff000000u;
        }
    roundtrip("mixed", path, img, 290, 250, 300, 0);
    roundtrip("one pixel", path, img + 150, 1, 1, 300, 0);
    for (int y = 0; y < 250; y++)                         /* alpha: opaque, a ramp, and noise */
        for (int x = 100; x < 300; x++)
            img[y * 300 + x] = (img[y * 300 + x] & 0xffffff)
                             | (x < 200 ? (uint32_t)(x + y) & 0xff : img[y * 300 + x - 1] & 0xff) << 24;
    roundtrip("mixed, RGBA", path, img, 290, 250, 300, 1);
    for (int i = 0; i < 300 * 260; i++) img[i] = 0xff000000u;    /* long runs: max-length matches */
    roundtrip("black", path, img, 300, 260, 300, 0);
    roundtrip("black, RGBA", path, img, 300, 260, 300, 1);
    remove(path);
    if (fails) return 1;
    printf("ok   png: written RGB and RGBA images decode to the same pixels (CRCs, zlib, filters)\n");
    return 0;
}
