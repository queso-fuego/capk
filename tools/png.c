/* png: see png.h */
#include "png.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *p; size_t n, cap; uint32_t bits; int nbits; } buf;

static int grow(buf *b, size_t more)
{
    if (b->n + more <= b->cap) return 0;
    size_t cap = b->cap ? b->cap : 4096;
    while (cap < b->n + more) cap *= 2;
    uint8_t *p = realloc(b->p, cap);
    if (!p) return -1;
    b->p = p; b->cap = cap;
    return 0;
}
static int put(buf *b, const void *d, size_t n)
{
    if (!n) return 0;
    if (grow(b, n)) return -1;
    memcpy(b->p + b->n, d, n);
    b->n += n;
    return 0;
}
static int put32(buf *b, uint32_t v)
{
    uint8_t d[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return put(b, d, 4);
}

/* ------------------------------------------------------------------ deflate */

/* deflate writes bits least significant first; Huffman codes go most significant bit first */
static int bits(buf *b, uint32_t v, int n)
{
    b->bits |= v << b->nbits;
    b->nbits += n;
    while (b->nbits >= 8) {
        uint8_t byte = (uint8_t)b->bits;
        if (put(b, &byte, 1)) return -1;
        b->bits >>= 8;
        b->nbits -= 8;
    }
    return 0;
}
static int huff(buf *b, uint32_t code, int n)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= (code >> i & 1) << (n - 1 - i);
    return bits(b, r, n);
}
static int literal(buf *b, int v)    /* fixed codes for literal/length symbols 0..287 */
{
    if (v < 144) return huff(b, 0x30 + v, 8);
    if (v < 256) return huff(b, 0x190 + v - 144, 9);
    if (v < 280) return huff(b, v - 256, 7);
    return huff(b, 0xc0 + v - 280, 8);
}

static const uint16_t len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
    4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8,
    8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int match(buf *b, int len, int dist)
{
    int i = 28, j = 29;
    while (len_base[i] > len) i--;
    while (dist_base[j] > dist) j--;
    return literal(b, 257 + i) || bits(b, (uint32_t)(len - len_base[i]), len_extra[i])
        || huff(b, (uint32_t)j, 5) || bits(b, (uint32_t)(dist - dist_base[j]), dist_extra[j]);
}

#define WINDOW 32768
#define HASH_BITS 15
#define MAX_CHAIN 64

/* one final block with the fixed codes; greedy matching through hash chains */
static int deflate(buf *b, const uint8_t *d, size_t n)
{
    int32_t *head = malloc(sizeof *head << HASH_BITS), *prev = malloc(sizeof *prev * WINDOW);
    int err = !head || !prev;
    if (!err) {
        for (size_t i = 0; i < (size_t)1 << HASH_BITS; i++) head[i] = -1;
        err = bits(b, 1, 1) || bits(b, 1, 2);    /* BFINAL, BTYPE = fixed Huffman */
    }
    for (size_t i = 0; !err && i < n;) {
        int best = 0, dist = 0;
        if (i + 3 <= n) {
            uint32_t h = ((uint32_t)d[i] << 16 | (uint32_t)d[i + 1] << 8 | d[i + 2]) * 2654435761u
                         >> (32 - HASH_BITS);
            int max = n - i < 258 ? (int)(n - i) : 258;
            for (int32_t c = head[h], k = 0; c >= 0 && i - (size_t)c <= WINDOW && k < MAX_CHAIN;
                 c = prev[c % WINDOW], k++) {
                int l = 0;
                while (l < max && d[c + l] == d[i + l]) l++;
                if (l > best) { best = l; dist = (int)(i - (size_t)c); if (l == max) break; }
            }
            prev[i % WINDOW] = head[h];
            head[h] = (int32_t)i;
        }
        if (best >= 3) {
            err = match(b, best, dist);
            for (size_t k = i + 1; k < i + (size_t)best && k + 3 <= n; k++) {   /* index the rest */
                uint32_t h = ((uint32_t)d[k] << 16 | (uint32_t)d[k + 1] << 8 | d[k + 2])
                             * 2654435761u >> (32 - HASH_BITS);
                prev[k % WINDOW] = head[h];
                head[h] = (int32_t)k;
            }
            i += (size_t)best;
        } else {
            err = literal(b, d[i++]);
        }
    }
    if (!err) err = literal(b, 256) || bits(b, 0, 7);    /* end of block, flush to a byte */
    b->bits = 0; b->nbits = 0;
    free(head);
    free(prev);
    return err ? -1 : 0;
}

/* ------------------------------------------------------------------ PNG */

static uint32_t crc32(uint32_t crc, const uint8_t *d, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *d++;
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (0xedb88320u & -(crc & 1));
    }
    return ~crc;
}

static int chunk(buf *out, const char *type, const uint8_t *d, size_t n)
{
    size_t start = out->n + 4;
    if (put32(out, (uint32_t)n) || put(out, type, 4) || put(out, d, n)) return -1;
    return put32(out, crc32(0, out->p + start, n + 4));
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

int png_write(const char *path, const uint32_t *px, int w, int h, int stride, int alpha)
{
    int bpp = alpha ? 4 : 3;
    size_t row = (size_t)w * bpp;
    uint8_t *raw = malloc((row + 1) * (size_t)h), *cur = malloc(row), *up = calloc(row, 1),
            *try = malloc(row);
    buf z = { 0 }, out = { 0 };
    int ret = -1;
    errno = 0;
    if (!raw || !cur || !up || !try) goto done;

    /* each row takes the filter (none, sub, up, paeth) with the smallest sum of |bytes| */
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = px[(size_t)y * stride + x];
            for (int k = 0; k < bpp; k++) cur[x * bpp + k] = (uint8_t)(p >> 8 * k);
        }
        uint8_t *dst = raw + (size_t)y * (row + 1);
        long best = -1;
        for (int f = 0; f < 5; f++) {
            if (f == 3) continue;                       /* average: rarely wins on drawings */
            long sum = 0;
            for (size_t i = 0; i < row; i++) {
                int a = i >= (size_t)bpp ? cur[i - bpp] : 0, b = up[i];
                int c = i >= (size_t)bpp ? up[i - bpp] : 0;
                int pred = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : paeth(a, b, c);
                try[i] = (uint8_t)(cur[i] - pred);
                sum += try[i] < 128 ? try[i] : 256 - try[i];
            }
            if (best < 0 || sum < best) { best = sum; dst[0] = (uint8_t)f; memcpy(dst + 1, try, row); }
        }
        memcpy(up, cur, row);
    }

    /* zlib: header, deflate, Adler-32 */
    uint8_t zhead[2] = { 0x78, 0x01 };
    if (put(&z, zhead, 2) || deflate(&z, raw, (row + 1) * (size_t)h)) goto done;
    uint32_t s1 = 1, s2 = 0;
    for (size_t i = 0; i < (row + 1) * (size_t)h; i++) { s1 = (s1 + raw[i]) % 65521; s2 = (s2 + s1) % 65521; }
    if (put32(&z, s2 << 16 | s1)) goto done;

    uint8_t ihdr[13] = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w,
                         (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h,
                         8, alpha ? 6 : 2, 0, 0, 0 };    /* 8 bits, RGB(A), deflate, no interlace */
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    if (put(&out, sig, 8) || chunk(&out, "IHDR", ihdr, 13) || chunk(&out, "IDAT", z.p, z.n)
        || chunk(&out, "IEND", NULL, 0))
        goto done;

    FILE *f = fopen(path, "wb");
    if (!f) goto done;
    int werr = fwrite(out.p, 1, out.n, f) != out.n;
    if (fclose(f) || werr) { if (!errno) errno = EIO; goto done; }
    ret = 0;
done:
    if (ret && !errno) errno = ENOMEM;
    free(raw); free(cur); free(up); free(try); free(z.p); free(out.p);
    return ret;
}
