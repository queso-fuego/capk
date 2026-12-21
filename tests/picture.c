/* capk_image_decode for the host, where Android's decoder is not: PNGs of 8 bits a channel, or a
 * palette, not interlaced, which is what the emoji fonts have. One too large is shrunk by
 * averaging, as near to what the phone does as the tests need. */
#include "capk.h"
#include <android/font_matcher.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static unsigned be32(const uint8_t *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }

static int near(int a, int b, int c)                    /* PNG's Paeth filter */
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

void capk_image_free(capk_canvas *img) { free(img->px); memset(img, 0, sizeof *img); }

static int read_png(const uint8_t *d, size_t n, capk_canvas *img)
{
    static const uint8_t sign[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 26, '\n' };
    if (n < 33 || memcmp(d, sign, 8)) return -1;
    unsigned w = be32(d + 16), h = be32(d + 20), bits = d[24], kind = d[25], npal = 0;
    unsigned ch = kind == 6 ? 4 : kind == 2 ? 3 : kind == 4 ? 2 : 1;
    if (!w || !h || w > 4096 || h > 4096 || d[28] || (bits != 8 && kind != 3)) return -1;
    size_t step = (bits * ch + 7) / 8, row = ((size_t)w * bits * ch + 7) / 8, got = (row + 1) * h;
    uint8_t *packed = malloc(n), *raw = malloc(got);
    uint32_t pal[256] = { 0 };
    size_t np = 0;
    uLongf len = (uLongf)got;
    int bad = !packed || !raw;
    for (size_t at = 8; !bad && at + 12 <= n; ) {
        size_t size = be32(d + at);
        const uint8_t *body = d + at + 8;
        if (size > n - at - 12) break;                  /* cut short */
        if (!memcmp(d + at + 4, "PLTE", 4))
            for (npal = 0; npal < size / 3 && npal < 256; npal++)
                pal[npal] = 0xff000000u | RGB(body[3 * npal], body[3 * npal + 1], body[3 * npal + 2]);
        else if (!memcmp(d + at + 4, "tRNS", 4))
            for (size_t i = 0; i < size && i < 256; i++) pal[i] = (pal[i] & 0xffffff) | (uint32_t)body[i] << 24;
        else if (!memcmp(d + at + 4, "IDAT", 4)) { memcpy(packed + np, body, size); np += size; }
        at += size + 12;
    }
    bad = bad || uncompress(raw, &len, packed, (uLong)np) != Z_OK || len != got;
    img->px = bad ? NULL : malloc((size_t)w * h * 4);
    img->w = img->stride = (int)w;
    img->h = (int)h;
    for (unsigned y = 0; img->px && y < h; y++) {
        uint8_t *r = raw + y * (row + 1) + 1, *up = y ? r - row - 1 : NULL;
        for (size_t x = 0; x < row; x++) {
            int a = x >= step ? r[x - step] : 0, b = up ? up[x] : 0, c = up && x >= step ? up[x - step] : 0, f = r[-1];
            r[x] = (uint8_t)(r[x] + (f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : f == 4 ? near(a, b, c) : 0));
        }
        for (unsigned x = 0; x < w; x++) {
            const uint8_t *p = r + (size_t)x * step;
            uint32_t v = kind == 3 ? pal[r[x * bits / 8] >> (8 - bits - x * bits % 8) & ((1u << bits) - 1)]
                       : RGB(p[0], p[ch > 2 ? 1 : 0], p[ch > 2 ? 2 : 0]);
            if (kind == 4 || kind == 6) v = (v & 0xffffff) | (uint32_t)p[ch - 1] << 24;
            uint32_t a = v >> 24, out = a << 24;
            for (int i = 0; i < 24; i += 8) out |= ((v >> i & 255) * a + 127) / 255 << i;
            img->px[(size_t)y * w + x] = out;
        }
    }
    free(packed);
    free(raw);
    return img->px ? 0 : -1;
}

int capk_image_decode(const void *data, size_t size, int max_w, int max_h, capk_canvas *img)
{
    memset(img, 0, sizeof *img);
    if (read_png(data, size, img)) { capk_image_free(img); return -1; }
    double k = 1;
    if (max_w > 0 && img->w > max_w) k = (double)max_w / img->w;
    if (max_h > 0 && img->h * k > max_h) k = (double)max_h / img->h;
    if (k == 1) return 0;
    int w = (int)(img->w * k + 0.5), h = (int)(img->h * k + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    uint32_t *px = malloc((size_t)w * (size_t)h * 4);
    for (int y = 0; px && y < h; y++)
        for (int x = 0; x < w; x++) {                   /* the mean of the source under it, its edges in part */
            double x0 = (double)x * img->w / w, x1 = (double)(x + 1) * img->w / w, sum[4] = { 0 }, all = 0;
            double y0 = (double)y * img->h / h, y1 = (double)(y + 1) * img->h / h;
            for (int j = (int)y0; j < img->h && j < y1; j++)
                for (int i = (int)x0; i < img->w && i < x1; i++) {
                    double part = ((i + 1 < x1 ? i + 1 : x1) - (i > x0 ? i : x0)) * ((j + 1 < y1 ? j + 1 : y1) - (j > y0 ? j : y0));
                    for (int s = 0; s < 4; s++) sum[s] += part * (img->px[j * img->stride + i] >> 8 * s & 255);
                    all += part;
                }
            px[y * w + x] = 0;
            for (int s = 0; s < 4; s++) px[y * w + x] |= (uint32_t)(sum[s] / all + 0.5) << 8 * s;
        }
    capk_image_free(img);
    *img = (capk_canvas){ px, w, h, w };
    return px ? 0 : -1;
}

/* the phone's language, which font.c asks for and tells the font matcher: none */
void AFontMatcher_setLocales(AFontMatcher *m, const char *tags) { (void)m; (void)tags; }
int __system_property_get(const char *name, char *value) { (void)name; *value = 0; return 0; }
