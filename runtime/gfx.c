/* capk software drawing: rectangles, circles, lines, 5x7 bitmap text, images, and the
   masks of TrueType glyphs (runtime/font.c). */
#include "capk.h"
#include <stdlib.h>
#include <string.h>

const capk__access_hooks *capk__access;    /* set by access.c once a screen reader asks */
int capk_access_on(void) { return capk__access != NULL; }

static void hspan(capk_canvas *c, int x0, int x1, int y, uint32_t color)
{
    if (y < 0 || y >= c->h) return;
    if (x0 < 0) x0 = 0;
    if (x1 > c->w) x1 = c->w;
    uint32_t *row = c->px + (size_t)y * c->stride;
    for (int x = x0; x < x1; x++) row[x] = color;
}

void capk_rect(capk_canvas *c, int x, int y, int w, int h, uint32_t color)
{
    if (capk__access) capk__access->rect(c, x, y, w, h);
    for (int j = y; j < y + h; j++) hspan(c, x, x + w, j, color);
}

void capk_clear(capk_canvas *c, uint32_t color) { capk_rect(c, 0, 0, c->w, c->h, color); }

void capk_circle(capk_canvas *c, int cx, int cy, int r, uint32_t color)
{
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) dx++;
        hspan(c, cx - dx, cx + dx + 1, cy + dy, color);
    }
}

void capk_line(capk_canvas *c, int x0, int y0, int x1, int y1, int thick, uint32_t color)
{
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    int r = thick / 2;
    for (;;) {
        if (r > 0) capk_circle(c, x0, y0, r, color);
        else if (x0 >= 0 && y0 >= 0 && x0 < c->w && y0 < c->h) c->px[(size_t)y0 * c->stride + x0] = color;
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* 5x7 font: 7 rows per glyph, low 5 bits of each row, bit 4 = leftmost pixel */
static const uint8_t font[128][7] = {
    ['0'] = {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, ['1'] = {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
    ['2'] = {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, ['3'] = {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E},
    ['4'] = {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, ['5'] = {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    ['6'] = {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, ['7'] = {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
    ['8'] = {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, ['9'] = {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
    ['A'] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, ['B'] = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
    ['C'] = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, ['D'] = {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},
    ['E'] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, ['F'] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
    ['G'] = {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, ['H'] = {0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
    ['I'] = {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, ['J'] = {0x07,0x02,0x02,0x02,0x02,0x12,0x0C},
    ['K'] = {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, ['L'] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F},
    ['M'] = {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, ['N'] = {0x11,0x11,0x19,0x15,0x13,0x11,0x11},
    ['O'] = {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, ['P'] = {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10},
    ['Q'] = {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, ['R'] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11},
    ['S'] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, ['T'] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04},
    ['U'] = {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, ['V'] = {0x11,0x11,0x11,0x11,0x11,0x0A,0x04},
    ['W'] = {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}, ['X'] = {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11},
    ['Y'] = {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}, ['Z'] = {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F},
    ['.'] = {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, [','] = {0x00,0x00,0x00,0x00,0x0C,0x04,0x08},
    [':'] = {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}, ['-'] = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00},
    ['('] = {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, [')'] = {0x08,0x04,0x02,0x02,0x02,0x04,0x08},
    ['!'] = {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, ['?'] = {0x0E,0x11,0x01,0x02,0x04,0x00,0x04},
    ['/'] = {0x00,0x01,0x02,0x04,0x08,0x10,0x00}, ['='] = {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00},
    ['+'] = {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, ['%'] = {0x18,0x19,0x02,0x04,0x08,0x13,0x03},
    ['\''] = {0x04,0x04,0x08,0x00,0x00,0x00,0x00}, ['_'] = {0x00,0x00,0x00,0x00,0x00,0x00,0x1F},
    ['*'] = {0x00,0x04,0x15,0x0E,0x15,0x04,0x00}, ['#'] = {0x0A,0x0A,0x1F,0x0A,0x1F,0x0A,0x0A},
    ['@'] = {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, ['&'] = {0x0C,0x12,0x14,0x08,0x15,0x12,0x0D},
    ['$'] = {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, ['~'] = {0x00,0x00,0x08,0x15,0x02,0x00,0x00},
    ['"'] = {0x0A,0x0A,0x00,0x00,0x00,0x00,0x00}, ['`'] = {0x08,0x04,0x00,0x00,0x00,0x00,0x00},
    [';'] = {0x00,0x0C,0x0C,0x00,0x0C,0x04,0x08},
    ['<'] = {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, ['>'] = {0x08,0x04,0x02,0x01,0x02,0x04,0x08},
    ['['] = {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, [']'] = {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E},
    ['{'] = {0x02,0x04,0x04,0x08,0x04,0x04,0x02}, ['}'] = {0x08,0x04,0x04,0x02,0x04,0x04,0x08},
    ['^'] = {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, ['|'] = {0x04,0x04,0x04,0x04,0x04,0x04,0x04},
    ['\\'] = {0x00,0x10,0x08,0x04,0x02,0x01,0x00},
};

/* what the font has no glyph for: a hollow box */
static const uint8_t no_glyph[7] = {0x1F,0x11,0x11,0x11,0x11,0x11,0x1F};

unsigned capk_utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned c = *p++, n = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2
                                   : c >= 0xf0 && c < 0xf5 ? 3 : 4;
    unsigned cp = n == 0 ? c : n == 1 ? c & 0x1f : n == 2 ? c & 0x0f : c & 0x07;
    if (n == 4) { *s = (const char *)p; return 0xfffd; }      /* not a lead byte */
    for (unsigned k = 0; k < n; k++, p++) {
        if ((*p & 0xc0) != 0x80) { *s = (const char *)p; return 0xfffd; }   /* cut short */
        cp = cp << 6 | (*p & 0x3f);
    }
    *s = (const char *)p;
    static const unsigned min[4] = {0, 0x80, 0x800, 0x10000};
    return cp < min[n] || cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000) ? 0xfffd : cp;
}

int capk_utf8_put(char *d, unsigned cp)
{
    int n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    static const unsigned char lead[5] = { 0, 0, 0xc0, 0xe0, 0xf0 };
    for (int i = n - 1; i > 0; i--, cp >>= 6) d[i] = (char)(0x80 | (cp & 0x3f));
    d[0] = (char)(lead[n] | cp);
    return n;
}

size_t capk_utf8_start(const char *s, size_t at)
{
    while (at && ((unsigned char)s[at] & 0xc0) == 0x80) at--;
    return at;
}

/* the character at *s as a search takes it: without case and accents, straight quotes, plain spaces */
static unsigned plain(const char **s)
{
    static const char latin[] = "aaaaaa.ceeeeiiii.nooooo.ouuuuy..",       /* from U+00C0, and again from U+00E0 */
        more[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiii..jjkkkllllllllll"   /* from U+0100 */
                 "nnnnnnnnnoooooo..rrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    static const struct { unsigned short c, as; } greek[] = {
        { 0x386, 0x3b1 }, { 0x388, 0x3b5 }, { 0x389, 0x3b7 }, { 0x38a, 0x3b9 }, { 0x38c, 0x3bf }, { 0x38e, 0x3c5 },
        { 0x38f, 0x3c9 }, { 0x3ac, 0x3b1 }, { 0x3ad, 0x3b5 }, { 0x3ae, 0x3b7 }, { 0x3af, 0x3b9 }, { 0x3cc, 0x3bf },
        { 0x3cd, 0x3c5 }, { 0x3ce, 0x3c9 }, { 0x3c2, 0x3c3 },
    };
    unsigned c = capk_utf8_next(s);
    /* accents that are characters of their own, U+0300 to U+036F, go with the letter before them */
    for (const unsigned char *p = (const unsigned char *)*s;
         (p[0] == 0xcc && p[1] >= 0x80) || (p[0] == 0xcd && p[1] >= 0x80 && p[1] < 0xb0); p += 2) *s += 2;
    if (c == 0x2018 || c == 0x2019) return '\'';
    if (c == 0x201c || c == 0x201d) return '"';
    if (c == 0xa0 || c == '\n') return ' ';
    if (c == 0x2013 || c == 0x2010 || c == 0x2011) return '-';
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c == 0xff) return 'y';
    if (c >= 0xc0 && c < 0x180) {
        char as = c < 0x100 ? latin[(c - 0xc0) % 32] : more[c - 0x100];
        if (as != '.') return (unsigned char)as;
        return c >= 0x100 ? c | 1 : c < 0xdf && c != 0xd7 ? c + 32 : c;
    }
    if (c >= 0x386 && c <= 0x3ce)
        for (size_t i = 0; i < sizeof greek / sizeof *greek; i++) if (greek[i].c == c) return greek[i].as;
    if ((c >= 0x391 && c <= 0x3a9) || (c >= 0x410 && c <= 0x42f)) return c + 32;
    if (c == 0x401 || c == 0x451) return 0x435;             /* Russian leaves its dots out */
    if (c >= 0x400 && c <= 0x40f) return c + 80;
    return c;
}

int capk_find(const char *text, int from, const char *find, int *len)
{
    if (!*find || from < 0) return -1;
    const char *f = find;
    unsigned first = plain(&f);
    for (const char *s = text + from; *s; ) {
        const char *start = s, *q = f, *t;
        if (plain(&s) != first) continue;
        for (t = s; *q && *t; ) if (plain(&q) != plain(&t)) { q = "x"; break; }
        if (!*q) { *len = (int)(t - start); return (int)(start - text); }
    }
    return -1;
}

int capk_splice(char *text, size_t size, int from, int to, const char *utf8)
{
    size_t len = strlen(text), k = strlen(utf8), rest = len - (size_t)to;
    if ((size_t)from + k + rest + 1 > size) return -1;
    memmove(text + from + k, text + to, rest + 1);
    memcpy(text + from, utf8, k);
    return (int)((size_t)from + k + rest);
}

int capk_text_width(int scale, const char *s)
{
    int n = 0;
    while (*s) { capk_utf8_next(&s); n++; }
    return n ? (n * 6 - 1) * scale : 0;
}

int capk__text(capk_canvas *c, int x, int y, int scale, uint32_t color, const char *s)
{
    int x0 = x;
    while (*s) {
        unsigned ch = capk_utf8_next(&s);
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        const uint8_t *g = ch < 128 ? font[ch] : no_glyph;
        for (int row = 0; c && row < 7; row++)
            for (int col = 0; col < 5; col++)
                if (g[row] & (0x10 >> col))
                    capk_rect(c, x + col * scale, y + row * scale, scale, scale, color);
        x += 6 * scale;
    }
    return x - x0;
}

int capk_text(capk_canvas *c, int x, int y, int scale, uint32_t color, const char *s)
{
    if (capk__access && c) capk__access->text(c, (capk_box){ x, y, capk_text_width(scale, s), 7 * scale }, s, strlen(s));
    return capk__text(c, x, y, scale, color, s);
}

/* Images: four 8-bit channels in a uint32_t, worked on two at a time (bytes 0 and 2, then 1
   and 3) in 16-bit lanes, so a product of a byte and a weight of at most 256 cannot spill into
   the next lane. */
#define LANES 0x00ff00ffu

/* a + (b - a) * f / 256 in each channel, f in 0..256 */
static uint32_t mix(uint32_t a, uint32_t b, uint32_t f)
{
    uint32_t lo = ((a & LANES) * (256 - f) + (b & LANES) * f) >> 8 & LANES;
    uint32_t hi = ((a >> 8 & LANES) * (256 - f) + (b >> 8 & LANES) * f) >> 8 & LANES;
    return lo | hi << 8;
}

/* x * k / 255 in each lane, rounded: t = x * k + 128, then (t + t / 256) / 256 */
static uint32_t scale255(uint32_t x, uint32_t k)
{
    uint32_t t = x * k + 0x00800080u;
    return (t + (t >> 8 & LANES)) >> 8 & LANES;
}

/* premultiplied s over d: s + d * (255 - alpha) / 255. Each color of s is at most its alpha,
   so no channel passes 255. */
static uint32_t over(uint32_t s, uint32_t d)
{
    uint32_t a = s >> 24;
    if (a == 255) return s;
    if (a == 0) return d;
    return s + scale255(d & LANES, 255 - a) + (scale255(d >> 8 & LANES, 255 - a) << 8);
}

void capk__alpha_draw(capk_canvas *c, const uint8_t *mask, int w, int h, int x, int y,
                      uint32_t color)
{
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = (int64_t)x + w > c->w ? c->w : x + w, y1 = (int64_t)y + h > c->h ? c->h : y + h;
    for (int py = y0; py < y1; py++) {
        const uint8_t *m = mask + (size_t)(py - y) * w + (x0 - x);
        uint32_t *dst = c->px + (size_t)py * c->stride;
        for (int px = x0; px < x1; px++, m++) {
            if (!*m) continue;
            uint32_t s = *m == 255 ? color
                       : scale255(color & LANES, *m) | scale255(color >> 8 & LANES, *m) << 8;
            dst[px] = over(s, dst[px]);
        }
    }
}

/* Where destination pixel i of n falls in a source n_src wide, sampling at pixel centers:
   the source pixel at or left of it, the next one (both clamped to the image) and the weight
   of the next one, 0..255. */
static void sample(int64_t i, int64_t n, int64_t n_src, int *at, int *next, uint32_t *f)
{
    int64_t u = ((2 * i + 1) * n_src << 16) / (2 * n) - 32768;    /* 16.16 */
    if (u < 0) u = 0;
    *at = (int)(u >> 16);
    *f = (uint32_t)(u >> 8 & 0xff);
    if (*at >= n_src - 1) { *at = (int)n_src - 1; *f = 0; }
    *next = *at + (*at < n_src - 1);
}

void capk_image_draw(capk_canvas *c, const capk_canvas *img, int x, int y, int w, int h)
{
    if (!img->px || img->w <= 0 || img->h <= 0 || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = (int64_t)x + w > c->w ? c->w : x + w, y1 = (int64_t)y + h > c->h ? c->h : y + h;
    if (x0 >= x1 || y0 >= y1) return;
    int n = x1 - x0;

    if (w == img->w && h == img->h) {                    /* same size: no filtering */
        for (int py = y0; py < y1; py++) {
            const uint32_t *src = img->px + (size_t)(py - y) * img->stride + (x0 - x);
            uint32_t *dst = c->px + (size_t)py * c->stride + x0;
            for (int i = 0; i < n; i++) dst[i] = over(src[i], dst[i]);
        }
        return;
    }
    int *col = malloc((size_t)n * 2 * sizeof *col);
    uint32_t *fx = malloc((size_t)n * sizeof *fx);
    if (!col || !fx) { free(col); free(fx); return; }
    for (int i = 0; i < n; i++) sample(x0 - x + i, w, img->w, &col[2 * i], &col[2 * i + 1], &fx[i]);
    for (int py = y0; py < y1; py++) {
        int r0, r1;
        uint32_t fy;
        sample(py - y, h, img->h, &r0, &r1, &fy);
        const uint32_t *top = img->px + (size_t)r0 * img->stride, *bot = img->px + (size_t)r1 * img->stride;
        uint32_t *dst = c->px + (size_t)py * c->stride + x0;
        for (int i = 0; i < n; i++) {
            int a = col[2 * i], b = col[2 * i + 1];
            uint32_t s = mix(mix(top[a], top[b], fx[i]), mix(bot[a], bot[b], fx[i]), fy);
            dst[i] = over(s, dst[i]);
        }
    }
    free(col);
    free(fx);
}

/* Camera frames: YUV 4:2:0 into RGB, turned and mirrored as they are copied. Full-range
   BT.601, as Android's cameras give it (JFIF), read in 2x2 blocks that share their U and V. */
static uint32_t yuv_px(int y, int rv, int guv, int bu)
{
    y = (y << 16) + 32768;
    int r = (y + rv) >> 16, g = (y + guv) >> 16, b = (y + bu) >> 16;
    if ((unsigned)r > 255) r = r < 0 ? 0 : 255;
    if ((unsigned)g > 255) g = g < 0 ? 0 : 255;
    if ((unsigned)b > 255) b = b < 0 ? 0 : 255;
    return RGB(r, g, b);
}

/* Sets c's size for a w x h picture turned clockwise by turn degrees and then mirrored left
   to right if mirror, and where its pixel x, y goes in c->px: o + x * sx + y * sy. That is
   linear in x and y, so one step across and one down cover every turn and mirror. */
static void place(int w, int h, int turn, int mirror, capk_canvas *c, ptrdiff_t *o,
                  ptrdiff_t *sx, ptrdiff_t *sy)
{
    int side = turn == 90 || turn == 270;
    c->w = side ? h : w;
    c->h = side ? w : h;
    c->stride = c->w;
    ptrdiff_t at[3];                               /* where (0, 0), (1, 0) and (0, 1) go */
    static const int pts[3][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 } };
    for (int i = 0; i < 3; i++) {
        int x = pts[i][0], y = pts[i][1], dx, dy;
        switch (turn) {
        case 90:  dx = h - 1 - y; dy = x; break;
        case 180: dx = w - 1 - x; dy = h - 1 - y; break;
        case 270: dx = y; dy = w - 1 - x; break;
        default:  dx = x; dy = y; break;
        }
        if (mirror) dx = c->w - 1 - dx;
        at[i] = (ptrdiff_t)dy * c->stride + dx;
    }
    *o = at[0];
    *sx = at[1] - at[0];
    *sy = at[2] - at[0];
}

void capk__yuv_to_canvas(const capk__yuv *f, int turn, int mirror, capk_canvas *c)
{
    int w = f->w & ~1, h = f->h & ~1;
    ptrdiff_t o, sx, sy;
    place(w, h, turn, mirror, c, &o, &sx, &sy);
    uint32_t *px = c->px;
    for (int j = 0; j < h; j += 2) {
        const uint8_t *y0 = f->y + (size_t)j * f->y_stride, *y1 = y0 + f->y_stride;
        const uint8_t *u = f->u + (size_t)(j / 2) * f->uv_stride;
        const uint8_t *v = f->v + (size_t)(j / 2) * f->uv_stride;
        ptrdiff_t d0 = o + j * sy, d1 = d0 + sy;
        for (int i = 0; i < w; i += 2, u += f->uv_step, v += f->uv_step) {
            int cu = *u - 128, cv = *v - 128;
            int rv = 91881 * cv, guv = -22554 * cu - 46802 * cv, bu = 116130 * cu;
            ptrdiff_t a = i * sx, b = a + sx;
            px[d0 + a] = yuv_px(y0[i], rv, guv, bu);
            px[d0 + b] = yuv_px(y0[i + 1], rv, guv, bu);
            px[d1 + a] = yuv_px(y1[i], rv, guv, bu);
            px[d1 + b] = yuv_px(y1[i + 1], rv, guv, bu);
        }
    }
}
