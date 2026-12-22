/* Color emoji, from the phone's own font for them. First what is one character: a flag is two
 * code points and a family can be seven, which the font's ligatures (GSUB) turn into one glyph.
 * Then the picture. Newer fonts have it as a tree of shapes, each filled with a color or a
 * gradient (COLR version 1); older ones, and Android's flags, as PNG images in a few sizes
 * (CBDT, sbix). Either is made once for each size and kept.
 * What a font has is told from its tables, so any thread may measure; only the main one draws. */
#include "font.h"
#include <android/font_matcher.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CPS 32                      /* code points in one emoji; the longest have 10 or so */
#define KEPT 512                        /* hash slots for pictures; emptied at half full */
#define KEPT_BYTES (12 << 20)           /* or when the pictures pass 12 MiB */
#define MAX_DEPTH 24                    /* paints inside paints */
#define MAX_LAYERS 4                    /* composites inside composites, each a picture or two */
#define MAX_PAINTS 4000                 /* in one picture */
#define MAX_STOPS 64                    /* in one gradient */

/* ------------------------------------------------------------------ characters */

#define ZWJ 0x200d
#define KEYCAP 0x20e3
#define AS_TEXT 0xfe0e                  /* variation selectors after a character that can be either */
#define AS_EMOJI 0xfe0f

static int in(const unsigned (*r)[2], int n, unsigned cp)
{
    for (int i = 0; i < n && cp >= r[i][0]; i++) if (cp <= r[i][1]) return 1;
    return 0;
}
#define IN(table, cp) in(table, (int)(sizeof table / sizeof *table), cp)

static int letter(unsigned cp) { return cp >= 0x1f1e6 && cp <= 0x1f1ff; }      /* two make a flag */
static int skin(unsigned cp) { return cp >= 0x1f3fb && cp <= 0x1f3ff; }
static int tag(unsigned cp) { return cp >= 0xe0020 && cp <= 0xe007f; }  /* spell a region after a black flag */

/* what goes with the character before it */
static int mark(unsigned cp)
{
    static const unsigned marks[][2] = {
        { 0x300, 0x36f }, { 0x483, 0x489 }, { 0x1ab0, 0x1aff }, { 0x1dc0, 0x1dff }, { 0x200c, ZWJ },
        { 0x20d0, 0x20f0 }, { 0x3099, 0x309a }, { 0xfe00, 0xfe0f }, { 0xfe20, 0xfe2f },
        { 0xe0020, 0xe007f }, { 0xe0100, 0xe01ef },
    };
    return cp >= 0x300 && IN(marks, cp);
}

/* what can be a picture, and so be joined to another by a ZWJ */
static int pictorial(unsigned cp)
{
    static const unsigned some[][2] = {
        { 0xa9, 0xa9 }, { 0xae, 0xae }, { 0x203c, 0x203c }, { 0x2049, 0x2049 }, { 0x2122, 0x2122 },
        { 0x2139, 0x2139 }, { 0x2190, 0x21ff }, { 0x2300, 0x23ff }, { 0x24c2, 0x24c2 },
        { 0x25a0, 0x27bf }, { 0x2900, 0x297f }, { 0x2b00, 0x2bff }, { 0x3030, 0x3030 },
        { 0x303d, 0x303d }, { 0x3297, 0x3297 }, { 0x3299, 0x3299 }, { 0x1f000, 0x1f1e5 },
        { 0x1f200, 0x1faff },
    };
    return cp >= 0xa9 && IN(some, cp);
}

/* the characters below U+1F000 that are emoji unless a selector says otherwise */
static int emoji_first(unsigned cp)
{
    static const unsigned some[][2] = {
        { 0x231a, 0x231b }, { 0x23e9, 0x23ec }, { 0x23f0, 0x23f0 }, { 0x23f3, 0x23f3 }, { 0x25fd, 0x25fe },
        { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267f, 0x267f }, { 0x2693, 0x2693 }, { 0x26a1, 0x26a1 },
        { 0x26aa, 0x26ab }, { 0x26bd, 0x26be }, { 0x26c4, 0x26c5 }, { 0x26ce, 0x26ce }, { 0x26d4, 0x26d4 },
        { 0x26ea, 0x26ea }, { 0x26f2, 0x26f3 }, { 0x26f5, 0x26f5 }, { 0x26fa, 0x26fa }, { 0x26fd, 0x26fd },
        { 0x2705, 0x2705 }, { 0x270a, 0x270b }, { 0x2728, 0x2728 }, { 0x274c, 0x274c }, { 0x274e, 0x274e },
        { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27b0, 0x27b0 }, { 0x27bf, 0x27bf },
        { 0x2b1b, 0x2b1c }, { 0x2b50, 0x2b50 }, { 0x2b55, 0x2b55 },
    };
    return cp >= 0x1f000 || (cp >= 0x231a && IN(some, cp));
}

int capk__unseen(unsigned cp)
{
    return (cp >= 0x200b && cp <= 0x200f) || cp == 0x2060 || (cp >= 0xfe00 && cp <= 0xfe0f) || cp == 0xfeff ||
           (cp >= 0xe0000 && cp <= 0xe0fff);
}

/* ---- Korean syllables, which can be written as their letters, and kana with a voice mark (as in the
   names of files from a Mac) */

unsigned capk__together(unsigned a, unsigned b)
{
    if (a >= 0x1100 && a <= 0x1112 && b >= 0x1161 && b <= 0x1175) return 0xac00 + ((a - 0x1100) * 21 + b - 0x1161) * 28;
    if (a >= 0xac00 && a <= 0xd7a3 && (a - 0xac00) % 28 == 0 && b > 0x11a7 && b <= 0x11c2) return a + b - 0x11a7;
    if (b != 0x3099 && b != 0x309a) return 0;
    unsigned kana = a >= 0x30a1 && a <= 0x30f6 ? 0x60 : 0, k = a - kana;
    if (k >= 0x306f && k <= 0x307b && k % 3 == 0) return a + 1 + (b == 0x309a);         /* ha to ho */
    if (b == 0x309a) return 0;
    if (k == 0x3046) return a + 0x4e;                                                   /* u */
    return (k >= 0x304b && k <= 0x3062 && k % 2) || k == 0x3064 || k == 0x3066 || k == 0x3068 ? a + 1 : 0;
}

/* ---- where a line may end in text without spaces */

static int wide(unsigned cp)
{
    static const unsigned some[][2] = {
        { 0x2e80, 0x312f }, { 0x3190, 0x4dbf }, { 0x4e00, 0x9fff }, { 0xac00, 0xd7a3 }, { 0xf900, 0xfaff },
        { 0xfe30, 0xfe4f }, { 0xff01, 0xff60 }, { 0xffe0, 0xffe6 }, { 0x20000, 0x3ffff },
    };
    return cp >= 0x2e80 && IN(some, cp);
}

static int one_of(const char *all, unsigned cp)
{
    while (*all) if (capk_utf8_next(&all) == cp) return 1;
    return 0;
}

int capk_char_breaks(const char *s, size_t at)
{
    if (!at || !s[at] || s[at] == ' ' || s[at] == '\n') return 0;
    const char *p = s + at;
    unsigned next = capk_utf8_next(&p), was;
    if (next < 0x80 && (unsigned char)s[at - 1] < 0x80) return 0;
    p = s + capk_utf8_start(s, at - 1);
    was = capk_utf8_next(&p);
    if ((!wide(was) && !wide(next)) || was <= ' ' || mark(next)) return 0;
    if (next >= 0x3400 && next <= 0x9fff && was >= 0x3400 && was <= 0x9fff) return 1;      /* most of Chinese: in neither list */
    return !one_of("、。，．・：；！？）］｝〕〉》」』】〙〗〟’”…‥ー々〻ゝゞヽヾ〜～％"
                   "ぁぃぅぇぉっゃゅょゎゕゖァィゥェォッャュョヮヵヶ,.:;!?)]}%", next) &&
           !one_of("（［｛〔〈《「『【〘〖〝‘“([{￥＄$", was);
}

static unsigned code(const char *s, size_t at)
{
    s += at;
    return *s ? capk_utf8_next(&s) : 0;
}

size_t capk_char_next(const char *s, size_t at)
{
    const char *p = s + at;
    if (!*p) return at;
    unsigned first = capk_utf8_next(&p), last = first;
    int picture = pictorial(first);
    if (first < 0x20) return (size_t)(p - s);
    if (letter(first) && letter(code(p, 0))) capk_utf8_next(&p);
    if (first >= 0x1100 && first <= 0xd7a3)             /* a syllable of two or three */
        for (unsigned whole; (whole = capk__together(last, code(p, 0))); last = whole) capk_utf8_next(&p);
    for (unsigned cp; (cp = code(p, 0)); last = cp) {
        if (!mark(cp) && !(picture && (skin(cp) || (last == ZWJ && pictorial(cp))))) break;
        capk_utf8_next(&p);
    }
    return (size_t)(p - s);
}

size_t capk_char_start(const char *s, size_t at)
{
    size_t p = at = capk_utf8_start(s, at);
    while (p > 0) {                     /* back to where one starts for certain, then on again */
        size_t before = capk_utf8_start(s, p - 1);
        unsigned cp = code(s, p), was = code(s, before);
        if (!mark(cp) && !skin(cp) && was != ZWJ && !(letter(cp) && letter(was)) && !(cp >= 0x1161 && cp <= 0x11c2)) break;
        p = before;
    }
    for (size_t next; p < at && (next = capk_char_next(s, p)) <= at; ) p = next;
    return p;
}

/* ------------------------------------------------------------------ the fonts */

/* the font for emoji and the one for flags, if that is another */
typedef struct { capk_font *f[2]; } set;

static capk_font *match(AFontMatcher *m, const uint16_t *text, uint32_t n, const capk_font *other, char *was, size_t size)
{
    AFont *af = AFontMatcher_match(m, "sans-serif", text, n, NULL);
    const char *path = af ? AFont_getFontFilePath(af) : NULL;
    capk_font *f = NULL;
    if (path && !(other && !strcmp(path, was))) {
        f = capk__font_file(path, (int)AFont_getCollectionIndex(af), 1);
        if (f && !(f->colr && f->cpal) && !f->sbix && !(f->cblc && f->cbdt)) { capk_font_free(f); f = NULL; }
        if (f) {
            strncpy(was, path, size - 1);
            LOGI("font: emoji are %s", path);
        }
    }
    if (af) AFont_close(af);
    return f;
}

static const set *fonts(void)
{
    static set *all;
    set *s = GET(&all);
    if (s) return s;
    static const uint16_t face[] = { 0xd83d, 0xde00 }, flag[] = { 0xd83c, 0xddfa, 0xd83c, 0xddf3 };
    static const set none;
    char path[256] = { 0 };
    AFontMatcher *m = AFontMatcher_create();
    s = calloc(1, sizeof *s);
    if (s && m) {
        s->f[0] = match(m, face, 2, NULL, path, sizeof path);
        s->f[1] = match(m, flag, 4, s->f[0], path, sizeof path);
    }
    if (m) AFontMatcher_destroy(m);
    if (!s) return &none;
    set *first = NULL;                  /* another thread may have been as quick */
    if (__atomic_compare_exchange_n(&all, &first, s, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return s;
    capk_font_free(s->f[0]);
    capk_font_free(s->f[1]);
    free(s);
    return first;
}

/* ------------------------------------------------------------------ ligatures */

/* where glyph g is in the coverage table at at, or -1 */
static int covered(const capk_font *f, uint64_t at, uint32_t g)
{
    int ranges = u16(f, at) == 2, lo = 0, hi = (int)u16(f, at + 2) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint64_t r = at + 4 + (uint64_t)mid * (ranges ? 6 : 2);
        uint32_t from = u16(f, r), to = ranges ? u16(f, r + 2) : from;
        if (g < from) hi = mid - 1;
        else if (g > to) lo = mid + 1;
        else return ranges ? (int)(u16(f, r + 4) + g - from) : mid;
    }
    return -1;
}

typedef struct { uint16_t g[MAX_CPS]; uint8_t quiet[MAX_CPS]; int n; } glyphs;   /* quiet: not drawn alone */

/* a ligature subtable at place i of the glyphs: 1 if one was made there */
static int ligature(const capk_font *f, uint64_t sub, glyphs *s, int i)
{
    int k = u16(f, sub) == 1 ? covered(f, sub + u16(f, sub + 2), s->g[i]) : -1;
    if (k < 0 || k >= (int)u16(f, sub + 4)) return 0;
    uint64_t list = sub + u16(f, sub + 6 + 2 * (uint64_t)k);
    for (uint32_t j = 0, n = u16(f, list); j < n; j++) {
        uint64_t one = list + u16(f, list + 2 + 2 * (uint64_t)j);
        int parts = (int)u16(f, one + 2), same = 1;
        if (parts < 1 || i + parts > s->n) continue;
        while (same < parts && s->g[i + same] == u16(f, one + 2 + 2 * (uint64_t)same)) same++;
        if (same < parts) continue;
        s->g[i] = (uint16_t)u16(f, one);
        s->quiet[i] = 0;
        memmove(s->g + i + 1, s->g + i + parts, (size_t)(s->n - i - parts) * sizeof *s->g);
        memmove(s->quiet + i + 1, s->quiet + i + parts, (size_t)(s->n - i - parts));
        s->n -= parts - 1;
        return 1;
    }
    return 0;
}

/* the font's ligature lookups, in their order. An emoji font has no others for these: the rest of
   its rules are for sequences that it does not have. */
static void join(const capk_font *f, glyphs *s)
{
    if (!f->gsub) return;
    uint64_t lookups = f->gsub + u16(f, f->gsub + 8);
    for (uint32_t i = 0, n = u16(f, lookups); i < n && s->n > 1; i++) {
        uint64_t l = lookups + u16(f, lookups + 2 + 2 * (uint64_t)i);
        uint32_t type = u16(f, l), subs = u16(f, l + 4);
        if (type != 4 && type != 7) continue;
        for (int at = 0; at < s->n; at++)
            for (uint32_t j = 0; j < subs; j++) {
                uint64_t sub = l + u16(f, l + 6 + 2 * (uint64_t)j);
                if (type == 7) {                       /* the real one is further off */
                    if (u16(f, sub + 2) != 4) break;
                    sub += u32(f, sub + 4);
                }
                if (ligature(f, sub, s, at)) break;
            }
    }
}

/* ------------------------------------------------------------------ images: CBDT and sbix */

typedef struct { uint64_t at; uint32_t len; float left, top, scale; } image;     /* scale: to 1 pixel per em */

/* the smallest size that is large enough, or else the largest */
static int better(int ppem, int best, int px)
{
    return ppem > 0 && (!best || (best < px ? ppem > best : ppem >= px && ppem < best));
}

static int find_cbdt(const capk_font *f, int g, int px, image *im)
{
    int best = 0;
    for (uint32_t i = 0, sizes = f->cblc && f->cbdt ? u32(f, f->cblc + 4) : 0; i < sizes && i < 64; i++) {
        uint64_t r = f->cblc + 8 + 48 * (uint64_t)i, list = f->cblc + (uint64_t)u32(f, r);
        int ppem = (int)u8(f, r + 45);
        if (!better(ppem, best, px)) continue;
        for (uint32_t j = 0, n = u32(f, r + 8); j < n && list + 8 * (uint64_t)j < f->n; j++) {
            uint64_t e = list + 8 * (uint64_t)j;
            int from = (int)u16(f, e), to = (int)u16(f, e + 2);
            if (g < from || g > to) continue;
            uint64_t t = list + u32(f, e + 4), k = (uint64_t)(g - from);
            uint32_t kind = u16(f, t), form = u16(f, t + 2), a, b;
            if (kind == 1) { a = u32(f, t + 8 + 4 * k); b = u32(f, t + 12 + 4 * k); }
            else if (kind == 3) { a = u16(f, t + 8 + 2 * k); b = u16(f, t + 10 + 2 * k); }
            else break;
            uint32_t skip = form == 17 ? 9 : form == 18 ? 12 : 0;      /* the image's measures and length */
            uint64_t d = f->cbdt + (uint64_t)u32(f, t + 4) + a;
            if (!skip || b <= a || b - a <= skip || d + (b - a) > (uint64_t)f->cbdt + f->cbdt_n) break;
            *im = (image){ d + skip, b - a - skip, (float)(int8_t)u8(f, d + 2) / (float)ppem,
                           -(float)(int8_t)u8(f, d + 3) / (float)ppem, 1 / (float)ppem };
            best = ppem;
            break;
        }
    }
    return best != 0;
}

static int find_sbix(const capk_font *f, int g, int px, image *im)
{
    int best = 0;
    for (uint32_t i = 0, sizes = f->sbix ? u32(f, f->sbix + 4) : 0; i < sizes && i < 64; i++) {
        uint64_t r = f->sbix + (uint64_t)u32(f, f->sbix + 8 + 4 * (uint64_t)i);
        int ppem = (int)u16(f, r);
        if (!better(ppem, best, px)) continue;
        uint32_t a = u32(f, r + 4 + 4 * (uint64_t)g), b = u32(f, r + 8 + 4 * (uint64_t)g);
        uint64_t d = r + a;
        if (b <= a || b - a < 8 + 24 || r + b > f->n || u32(f, d + 4) != 0x706e6720) continue;    /* 'png ' */
        /* it sits on the lower left corner of the glyph's box, moved by so much */
        uint64_t box = !f->glyf ? 0 : f->glyf + (f->loca_long ? (uint64_t)u32(f, f->loca + 4 * (uint64_t)g)
                                                              : 2 * (uint64_t)u16(f, f->loca + 2 * (uint64_t)g));
        float x = (box ? (float)s16(f, box + 2) / (float)f->upem : 0) + (float)s16(f, d) / (float)ppem;
        float y = (box ? (float)s16(f, box + 4) / (float)f->upem : 0) + (float)s16(f, d + 2) / (float)ppem;
        float h = (float)u32(f, d + 8 + 20) / (float)ppem;                /* the PNG's height, in its header */
        *im = (image){ d + 8, b - a - 8, x, -y - h, 1 / (float)ppem };
        best = ppem;
    }
    return best != 0;
}

/* ------------------------------------------------------------------ paints: COLR version 1 */

/* glyph g's paint, or 0 */
static uint64_t find_paint(const capk_font *f, int g)
{
    if (!f->colr || !f->cpal || u16(f, f->colr) != 1 || !u32(f, f->colr + 14)) return 0;
    uint64_t list = f->colr + (uint64_t)u32(f, f->colr + 14);
    int64_t lo = 0, hi = (int64_t)u32(f, list) - 1;
    while (lo <= hi) {
        int64_t mid = (lo + hi) / 2;
        uint64_t r = list + 4 + 6 * (uint64_t)mid;
        int here = r + 6 <= f->n ? (int)u16(f, r) : 0x10000;
        if (g < here) hi = mid - 1;
        else if (g > here) lo = mid + 1;
        else return list + u32(f, r + 2);
    }
    return 0;
}

/* the box that glyph g's picture stays in, in font units: 0 if the font does not say */
static int find_clip(const capk_font *f, int g, int box[4])
{
    if (!u32(f, f->colr + 22)) return 0;
    uint64_t list = f->colr + (uint64_t)u32(f, f->colr + 22);
    int64_t lo = 0, hi = (int64_t)u32(f, list + 1) - 1;
    while (lo <= hi) {
        int64_t mid = (lo + hi) / 2;
        uint64_t r = list + 5 + 7 * (uint64_t)mid;
        if (r + 7 > f->n || g < (int)u16(f, r)) hi = mid - 1;
        else if (g > (int)u16(f, r + 2)) lo = mid + 1;
        else {
            uint64_t b = list + (u16(f, r + 4) << 8 | u8(f, r + 6));
            for (int i = 0; i < 4; i++) box[i] = s16(f, b + 1 + 2 * (uint64_t)i);
            return box[2] > box[0] && box[3] > box[1];
        }
    }
    return 0;
}

typedef struct { float r, g, b, a; } color;             /* premultiplied, 0..1 */
typedef struct { int x0, y0, x1, y1; uint8_t *m; } mask; /* what may be painted: m NULL: all of the box */
typedef struct {
    const capk_font *f;
    float k;                                            /* pixels per font unit */
    int x, y, w, h;                                     /* the picture's place from the pen, and its size */
    uint32_t ink;                                       /* the text's color, which a paint may ask for */
    int paints, depth, layers;
} painter;

static xform after(xform m, xform t)                    /* t, then m */
{
    return (xform){ m.a * t.a + m.c * t.b, m.b * t.a + m.d * t.b, m.a * t.c + m.c * t.d, m.b * t.c + m.d * t.d,
                    m.a * t.e + m.c * t.f + m.e, m.b * t.e + m.d * t.f + m.f };
}

static uint64_t off24(const painter *p, uint64_t at, uint64_t by)
{
    uint32_t off = u16(p->f, at + by) << 8 | u8(p->f, at + by + 2);
    return off ? at + off : 0;
}

static color palette(const painter *p, uint32_t i, float alpha)
{
    const capk_font *f = p->f;
    float r, g, b, a;
    if (i == 0xffff) {
        a = (float)(p->ink >> 24) / 255;
        r = (float)(p->ink & 255) / 255; g = (float)(p->ink >> 8 & 255) / 255; b = (float)(p->ink >> 16 & 255) / 255;
        return (color){ r * alpha, g * alpha, b * alpha, a * alpha };
    }
    if (i >= u16(f, f->cpal + 2)) return (color){ 0, 0, 0, 0 };
    uint64_t at = f->cpal + (uint64_t)u32(f, f->cpal + 8) + 4 * ((uint64_t)u16(f, f->cpal + 12) + i);
    b = (float)u8(f, at) / 255; g = (float)u8(f, at + 1) / 255; r = (float)u8(f, at + 2) / 255;
    a = (float)u8(f, at + 3) / 255 * (alpha < 0 ? 0 : alpha > 1 ? 1 : alpha);
    return (color){ r * a, g * a, b * a, a };
}

static uint32_t byte(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (uint32_t)(v * 255 + 0.5f); }
static uint32_t pack(color c)
{
    uint32_t a = byte(c.a), r = byte(c.r), g = byte(c.g), b = byte(c.b);
    return a << 24 | (b < a ? b : a) << 16 | (g < a ? g : a) << 8 | (r < a ? r : a);
}
static color unpack(uint32_t v)
{
    return (color){ (float)(v & 255) / 255, (float)(v >> 8 & 255) / 255, (float)(v >> 16 & 255) / 255, (float)(v >> 24) / 255 };
}

#define SHADES 256
typedef struct { float from, to; int extend; uint32_t shade[SHADES + 1]; } ramp;

/* the colors along a gradient, from the paint's color line */
static int make_ramp(const painter *p, uint64_t at, int varies, ramp *r)
{
    const capk_font *f = p->f;
    struct { float at; color c; } s[MAX_STOPS];
    int n = at ? (int)u16(f, at + 1) : 0;
    if (n < 1) return 0;
    if (n > MAX_STOPS) n = MAX_STOPS;
    r->extend = (int)u8(f, at);
    for (int i = 0; i < n; i++) {
        uint64_t e = at + 3 + (uint64_t)i * (varies ? 10 : 6);
        float where = f2dot14(f, e);
        color c = palette(p, u16(f, e + 2), f2dot14(f, e + 4));
        int k = i;
        for (; k > 0 && s[k - 1].at > where; k--) s[k] = s[k - 1];
        s[k].at = where;
        s[k].c = c;
    }
    r->from = s[0].at;
    r->to = s[n - 1].at;
    for (int i = 0, k = 0; i <= SHADES; i++) {
        float t = r->from + (r->to - r->from) * (float)i / SHADES;
        while (k + 2 < n && t >= s[k + 1].at) k++;
        if (n == 1) { r->shade[i] = pack(s[0].c); continue; }
        float span = s[k + 1].at - s[k].at, u = span > 0 ? (t - s[k].at) / span : 1;
        color a = s[k].c, b = s[k + 1].c;
        if (u > 1) u = 1;
        r->shade[i] = pack((color){ a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u, a.a + (b.a - a.a) * u });
    }
    return 1;
}

static uint32_t shade(const ramp *r, float t)
{
    if (!(r->to > r->from)) return r->shade[t < r->from ? 0 : SHADES];
    t = (t - r->from) / (r->to - r->from);
    if (r->extend == 1) t -= floorf(t);                 /* repeat */
    else if (r->extend == 2) { t = fabsf(t); t -= 2 * floorf(t / 2); if (t > 1) t = 2 - t; }       /* reflect */
    return r->shade[t > 0 ? t < 1 ? (int)(t * SHADES + 0.5f) : SHADES : 0];
}

/* s, times the mask's 0..255, over d */
static uint32_t cover(uint32_t s, uint32_t by, uint32_t d)
{
    uint32_t out = 0, keep = 255 - ((s >> 24) * by + 127) / 255;
    for (int i = 0; i < 32; i += 8) out |= (((s >> i & 255) * by + 127) / 255 + ((d >> i & 255) * keep + 127) / 255) << i;
    return out;
}

/* A color or a gradient, over all of the mask. kind: 0 one color, 1 linear, 2 radial, 3 sweep; v its
   measures, in font units through m. */
static void flood(const painter *p, uint32_t *dst, const mask *k, int kind, uint32_t one, const ramp *r, const float *v, xform m)
{
    float det = m.a * m.d - m.b * m.c;
    if (kind && !(fabsf(det) > 1e-9f)) return;
    for (int y = k->y0; y < k->y1; y++) {
        const uint8_t *by = k->m ? k->m + (size_t)(y - k->y0) * (size_t)(k->x1 - k->x0) : NULL;
        uint32_t *row = dst + (size_t)y * (size_t)p->w;
        for (int x = k->x0; x < k->x1; x++) {
            uint32_t some = by ? by[x - k->x0] : 255, s = one;
            if (!some) continue;
            if (kind) {                                 /* the middle of the pixel, back in font units */
                float fx = ((float)(p->x + x) + 0.5f) / p->k - m.e, fy = -((float)(p->y + y) + 0.5f) / p->k - m.f;
                float ux = (m.d * fx - m.c * fy) / det - v[0], uy = (m.a * fy - m.b * fx) / det - v[1], t;
                if (kind == 1) t = ux * v[2] + uy * v[3];
                else if (kind == 2) {                   /* the largest circle between the two that is here */
                    float dx = v[3], dy = v[4], r0 = v[2], dr = v[5], a = dx * dx + dy * dy - dr * dr;
                    float b = ux * dx + uy * dy + r0 * dr, c = ux * ux + uy * uy - r0 * r0;
                    if (fabsf(a) < 1e-3f) {
                        if (b == 0) continue;
                        t = c / (2 * b);
                        if (r0 + t * dr < 0) continue;
                    } else {
                        float d = b * b - a * c;
                        if (d < 0) continue;
                        d = sqrtf(d);
                        float t1 = (b + d) / a, t2 = (b - d) / a;
                        t = t1 > t2 ? t1 : t2;
                        if (r0 + t * dr < 0) t = t1 > t2 ? t2 : t1;
                        if (r0 + t * dr < 0) continue;
                    }
                } else {
                    float turn = atan2f(uy, ux) / 3.14159265f;          /* in half turns, from 0 to 2 */
                    if (turn < 0) turn += 2;
                    t = (turn - v[2]) / (v[3] - v[2]);
                }
                s = shade(r, t);
            }
            row[x] = cover(s, some, row[x]);
        }
    }
}

/* ---- two layers into one */

static float overlay(float b, float s) { return b <= 0.5f ? 2 * b * s : 1 - 2 * (1 - b) * (1 - s); }
static float blend(int mode, float s, float b)          /* plain colors, not premultiplied */
{
    switch (mode) {
    case 13: return s + b - s * b;                      /* screen */
    case 14: return overlay(b, s);
    case 15: return s < b ? s : b;                      /* darken */
    case 16: return s > b ? s : b;                      /* lighten */
    case 17: return b <= 0 ? 0 : s >= 1 ? 1 : fminf(1, b / (1 - s));       /* color dodge */
    case 18: return b >= 1 ? 1 : s <= 0 ? 0 : 1 - fminf(1, (1 - b) / s);   /* color burn */
    case 19: return overlay(s, b);                      /* hard light */
    case 20: {                                          /* soft light */
        if (s <= 0.5f) return b - (1 - 2 * s) * b * (1 - b);
        float d = b <= 0.25f ? ((16 * b - 12) * b + 4) * b : sqrtf(b);
        return b + (2 * s - 1) * (d - b);
    }
    case 21: return fabsf(s - b);                       /* difference */
    case 22: return s + b - 2 * s * b;                  /* exclusion */
    case 23: return s * b;                              /* multiply */
    }
    return s;                                           /* the four of hue and such: as if there were none */
}

static uint32_t compose(int mode, uint32_t src, uint32_t back)
{
    color s = unpack(src), b = unpack(back);
    float fs = 1, fb = 1 - s.a;                         /* source over */
    switch (mode) {
    case 0: return 0;
    case 1: return src;
    case 2: return back;
    case 4: fs = 1 - b.a; fb = 1; break;
    case 5: fs = b.a; fb = 0; break;                    /* in, out, atop, xor, plus */
    case 6: fs = 0; fb = s.a; break;
    case 7: fs = 1 - b.a; fb = 0; break;
    case 8: fs = 0; break;
    case 9: fs = b.a; break;
    case 10: fs = 1 - b.a; fb = s.a; break;
    case 11: fs = 1 - b.a; break;
    case 12: fb = 1; break;
    }
    if (mode >= 13 && s.a > 0 && b.a > 0) {
        float sc[3] = { s.r, s.g, s.b }, bc[3] = { b.r, b.g, b.b };
        for (int i = 0; i < 3; i++)
            sc[i] = (1 - b.a) * sc[i] + s.a * b.a * blend(mode, sc[i] / s.a, bc[i] / b.a);
        s.r = sc[0]; s.g = sc[1]; s.b = sc[2];
    }
    return pack((color){ s.r * fs + b.r * fb, s.g * fs + b.g * fb, s.b * fs + b.b * fb, s.a * fs + b.a * fb });
}

/* ---- the tree */

static void paint(painter *p, uint64_t at, xform m, const mask *k, uint32_t *dst);

/* the shape of glyph g, within the mask k: what is inside it is what the next paint is seen through */
static void paint_glyph(painter *p, int g, uint64_t next, xform m, const mask *k, uint32_t *dst)
{
    outline o = { NULL, 0, 0, 0, p->k };
    mask in;
    capk__font_outline(p->f, g, &m, &o);
    if (capk__font_bounds(&o, 1e6f, &in.x0, &in.y0, &in.x1, &in.y1)) {
        in.x0 -= p->x; in.x1 -= p->x; in.y0 -= p->y; in.y1 -= p->y;
        if (in.x0 < k->x0) in.x0 = k->x0;
        if (in.y0 < k->y0) in.y0 = k->y0;
        if (in.x1 > k->x1) in.x1 = k->x1;
        if (in.y1 > k->y1) in.y1 = k->y1;
        int w = in.x1 - in.x0;
        in.m = in.x0 < in.x1 && in.y0 < in.y1 ? capk__font_fill(&o, in.x0 + p->x, in.y0 + p->y, w, in.y1 - in.y0) : NULL;
        for (int y = in.y0; in.m && k->m && y < in.y1; y++) {
            uint8_t *a = in.m + (size_t)(y - in.y0) * (size_t)w;
            const uint8_t *b = k->m + (size_t)(y - k->y0) * (size_t)(k->x1 - k->x0) + (in.x0 - k->x0);
            for (int x = 0; x < w; x++) a[x] = (uint8_t)((a[x] * b[x] + 127) / 255);
        }
        if (in.m) paint(p, next, m, &in, dst);
        free(in.m);
    }
    free(o.s);
}

static void composite(painter *p, uint64_t at, xform m, const mask *k, uint32_t *dst)
{
    size_t n = (size_t)p->w * (size_t)p->h;
    if (p->layers >= MAX_LAYERS) return;
    uint32_t *src = calloc(n, 2 * sizeof *src), *back = src ? src + n : NULL;
    if (!src) return;
    mask all = { k->x0, k->y0, k->x1, k->y1, NULL };
    int mode = (int)u8(p->f, at + 4);
    p->layers++;
    paint(p, off24(p, at, 1), m, &all, src);
    paint(p, off24(p, at, 5), m, &all, back);
    p->layers--;
    for (int y = k->y0; y < k->y1; y++)
        for (int x = k->x0; x < k->x1; x++) {
            size_t i = (size_t)y * (size_t)p->w + (size_t)x;
            uint32_t by = k->m ? k->m[(size_t)(y - k->y0) * (size_t)(k->x1 - k->x0) + (size_t)(x - k->x0)] : 255;
            if (by) dst[i] = cover(compose(mode, src[i], back[i]), by, dst[i]);
        }
    free(src);
}

/* The transforms, 12 to 31: each kind is followed by the same with variations, which are for a
   variable font and not looked at; and most then by the same about a center. */
static xform turned(const painter *p, uint64_t at, int kind)
{
    const capk_font *f = p->f;
    xform t = { 1, 0, 0, 1, 0, 0 };
    uint64_t v = at + 4, center = 0;
    if (kind == 12) {
        uint64_t s = off24(p, at, 4);
        float n[6];
        for (int i = 0; i < 6; i++) n[i] = (float)(int32_t)u32(f, s + 4 * (uint64_t)i) / 65536;
        return s ? (xform){ n[0], n[1], n[2], n[3], n[4], n[5] } : t;
    }
    if (kind == 14) return (xform){ 1, 0, 0, 1, (float)s16(f, v), (float)s16(f, v + 2) };
    if (kind == 16 || kind == 18) { t.a = f2dot14(f, v); t.d = f2dot14(f, v + 2); center = v + 4; }
    else if (kind == 20 || kind == 22) { t.a = t.d = f2dot14(f, v); center = v + 2; }
    else if (kind == 24 || kind == 26) {
        float by = f2dot14(f, v) * 3.14159265f;
        t.a = t.d = cosf(by); t.b = sinf(by); t.c = -t.b;
        center = v + 2;
    } else {
        t.c = -tanf(f2dot14(f, v) * 3.14159265f);
        t.b = tanf(f2dot14(f, v + 2) * 3.14159265f);
        center = v + 4;
    }
    if (kind == 18 || kind == 22 || kind == 26 || kind == 30) {
        float x = (float)s16(f, center), y = (float)s16(f, center + 2);
        t.e = x - t.a * x - t.c * y;
        t.f = y - t.b * x - t.d * y;
    }
    return t;
}

static void gradient(const painter *p, uint64_t at, int kind, xform m, const mask *k, uint32_t *dst)
{
    const capk_font *f = p->f;
    ramp r;
    float v[6];
    if (!make_ramp(p, off24(p, at, 1), kind & 1, &r)) return;
    for (int i = 0; i < 6; i++) v[i] = (float)s16(f, at + 4 + 2 * (uint64_t)i);
    if (kind <= 5) {                                    /* from p0 to p1, its bands along p0 to p2 */
        float x1 = v[2] - v[0], y1 = v[3] - v[1], nx = v[5] - v[1], ny = -(v[4] - v[0]), n = nx * nx + ny * ny;
        if (n > 0) { float d = (x1 * nx + y1 * ny) / n; x1 = nx * d; y1 = ny * d; }
        n = x1 * x1 + y1 * y1;
        if (!(n > 0)) return;
        v[2] = x1 / n;
        v[3] = y1 / n;
        flood(p, dst, k, 1, 0, &r, v, m);
    } else if (kind <= 7) {                             /* two circles: x, y, radius */
        float c[6] = { v[0], v[1], (float)u16(f, at + 8), v[3] - v[0], v[4] - v[1], 0 };
        c[5] = (float)u16(f, at + 14) - c[2];
        if (c[3] == 0 && c[4] == 0 && c[5] == 0) return;
        flood(p, dst, k, 2, 0, &r, c, m);
    } else {                                            /* a center, and two angles in half turns less one */
        v[2] = f2dot14(f, at + 8) + 1;
        v[3] = f2dot14(f, at + 10) + 1;
        if (v[2] == v[3]) return;
        flood(p, dst, k, 3, 0, &r, v, m);
    }
}

static void paint(painter *p, uint64_t at, xform m, const mask *k, uint32_t *dst)
{
    const capk_font *f = p->f;
    if (!at || at >= f->n || p->depth >= MAX_DEPTH || ++p->paints > MAX_PAINTS) return;
    int kind = (int)u8(f, at);
    p->depth++;
    if (kind == 1) {
        uint64_t list = f->colr + (uint64_t)u32(f, f->colr + 18);
        uint32_t n = u8(f, at + 1), first = u32(f, at + 2), all = u32(f, list);
        for (uint32_t i = 0; i < n && first < all && i < all - first; i++)
            paint(p, list + u32(f, list + 4 + 4 * ((uint64_t)first + i)), m, k, dst);
    } else if (kind == 2 || kind == 3) {
        flood(p, dst, k, 0, pack(palette(p, u16(f, at + 1), f2dot14(f, at + 3))), NULL, NULL, m);
    } else if (kind >= 4 && kind <= 9) {
        gradient(p, at, kind, m, k, dst);
    } else if (kind == 10) {
        int g = (int)u16(f, at + 4);
        if (g < f->nglyphs) paint_glyph(p, g, off24(p, at, 1), m, k, dst);
    } else if (kind == 11) {
        paint(p, find_paint(f, (int)u16(f, at + 1)), m, k, dst);
    } else if (kind >= 12 && kind <= 31) {
        paint(p, off24(p, at, 1), after(m, turned(p, at, kind & ~1)), k, dst);
    } else if (kind == 32) {
        composite(p, at, m, k, dst);
    }
    p->depth--;
}

/* ------------------------------------------------------------------ pictures */

typedef struct {
    capk_font *f;                       /* NULL: a free slot */
    int g, px;
    int left, top, w, h;                /* where it goes from the pen on the baseline, and how large */
    capk_canvas c;                      /* px NULL: nothing to draw */
} picture;

static picture *kept;
static int nkept;
static size_t kept_bytes;

static void make_painted(picture *p, uint64_t at, uint32_t ink)
{
    capk_font *f = p->f;
    float k = (float)p->px / (float)f->upem;
    int box[4];
    if (!find_clip(f, p->g, box)) {                     /* with room for what leans out of it */
        box[0] = -f->upem / 2; box[2] = capk__font_units(f, p->g) + f->upem / 2;
        box[1] = -f->upem; box[3] = 3 * f->upem / 2;
    }
    float far = 4.0f * (float)p->px + 64;
    if ((float)box[0] * k < -far || (float)box[1] * k < -far || (float)box[2] * k > far || (float)box[3] * k > far) return;
    p->left = (int)floorf((float)box[0] * k);
    p->top = (int)floorf(-(float)box[3] * k);
    p->w = (int)ceilf((float)box[2] * k) - p->left;
    p->h = (int)ceilf(-(float)box[1] * k) - p->top;
    uint32_t *px = calloc((size_t)p->w * (size_t)p->h, sizeof *px);
    if (!px) return;
    painter all = { f, k, p->left, p->top, p->w, p->h, ink, 0, 0, 0 };
    mask whole = { 0, 0, p->w, p->h, NULL };
    paint(&all, at, (xform){ 1, 0, 0, 1, 0, 0 }, &whole, px);
    p->c = (capk_canvas){ px, p->w, p->h, p->w };
}

static void make_image(picture *p, const image *im)
{
    const uint8_t *d = p->f->d + im->at;
    if (im->len < 24 || memcmp(d + 1, "PNG", 3)) return;
    float k = (float)p->px * im->scale;
    uint32_t w = u32(p->f, im->at + 16), h = u32(p->f, im->at + 20);
    if (w > 1024 || h > 1024) return;
    p->left = (int)lroundf(im->left * (float)p->px);
    p->top = (int)lroundf(im->top * (float)p->px);
    p->w = (int)lroundf((float)w * k);
    p->h = (int)lroundf((float)h * k);
    if (p->w < 1 || p->h < 1 || p->w > 4 * p->px + 64 || p->h > 4 * p->px + 64) return;
    capk_image_decode(d, im->len, p->w, p->h, &p->c);   /* no larger than it is: drawn larger if need be */
}

static const picture *get(capk_font *f, int g, int px, uint32_t ink)
{
    if (!kept && !(kept = calloc(KEPT, sizeof *kept))) return NULL;
    if (nkept >= KEPT / 2 || kept_bytes > KEPT_BYTES) {
        for (int i = 0; i < KEPT; i++) if (kept[i].f) capk_image_free(&kept[i].c);
        memset(kept, 0, KEPT * sizeof *kept);
        nkept = 0;
        kept_bytes = 0;
    }
    uint32_t h = ((uint32_t)g * 2654435761u ^ (uint32_t)px * 40503u) % KEPT;
    for (; kept[h].f; h = (h + 1) % KEPT)
        if (kept[h].f == f && kept[h].g == g && kept[h].px == px) return &kept[h];
    picture *p = &kept[h];
    image im;
    uint64_t at = find_paint(f, g);
    *p = (picture){ .f = f, .g = g, .px = px };
    if (at) make_painted(p, at, ink);
    else if (find_sbix(f, g, px, &im) || find_cbdt(f, g, px, &im)) make_image(p, &im);
    nkept++;
    kept_bytes += (size_t)p->c.w * (size_t)p->c.h * 4;
    return p;
}

static void draw(capk_canvas *c, const picture *p, int x, int y, uint32_t alpha)
{
    if (alpha == 255) { capk_image_draw(c, &p->c, x + p->left, y + p->top, p->w, p->h); return; }
    size_t n = (size_t)p->c.stride * (size_t)p->c.h;
    capk_canvas faint = p->c;
    if (!p->c.px || !(faint.px = malloc(n * sizeof *faint.px))) return;
    for (size_t i = 0; i < n; i++) faint.px[i] = cover(p->c.px[i], alpha, 0);
    capk_image_draw(c, &faint, x + p->left, y + p->top, p->w, p->h);
    free(faint.px);
}

/* ------------------------------------------------------------------ in a text */

/* the code points as font f's glyphs: 0 if it has not got them all, in color. selectors: with a
   glyph for AS_EMOJI too, if it has one */
static int shape_with(const capk_font *f, const unsigned *cp, int n, int selectors, glyphs *s)
{
    image im;
    s->n = 0;
    for (int i = 0; i < n; i++) {
        if (cp[i] == AS_EMOJI && !selectors) continue;
        int g = capk__font_glyph(f, cp[i]);
        if (!g && capk__unseen(cp[i])) continue;
        if (!g) return 0;
        s->quiet[s->n] = (uint8_t)(capk__unseen(cp[i]) || tag(cp[i]));
        s->g[s->n++] = (uint16_t)g;
    }
    join(f, s);
    int k = 0;
    for (int i = 0; i < s->n; i++) {
        if (s->quiet[i]) continue;
        if (!find_paint(f, s->g[i]) && !find_sbix(f, s->g[i], 1, &im) && !find_cbdt(f, s->g[i], 1, &im)) return 0;
        s->g[k++] = s->g[i];
    }
    return s->n = k;
}

/* Most fonts' ligatures are without the selectors, which are to be dropped once they have said that
   this is an emoji; a few have them. */
static int shape(const capk_font *f, const unsigned *cp, int n, glyphs *s)
{
    int k = shape_with(f, cp, n, 0, s), some = 0;
    glyphs other;
    for (int i = 0; i < n; i++) some |= cp[i] == AS_EMOJI;
    if (k != 1 && some && shape_with(f, cp, n, 1, &other) && (!k || other.n < k)) { *s = other; k = other.n; }
    return k;
}

int capk__emoji(capk_canvas *c, const capk_font *f, int x, int base, int px, uint32_t color, const char *s, size_t n)
{
    unsigned cp[MAX_CPS];
    int count = 0, picked = 0, chosen = 0;
    for (const char *end = s + n; s < end; ) {
        if (count == MAX_CPS) return -1;
        cp[count++] = capk_utf8_next(&s);
        unsigned last = cp[count - 1];
        if (last == AS_TEXT) return -1;
        if (last == AS_EMOJI || last == KEYCAP || last == ZWJ || skin(last)) chosen = 1;
    }
    if (!count || (!chosen && !pictorial(cp[0]) && !letter(cp[0]) && !skin(cp[0]))) return -1;
    if (!chosen && !emoji_first(cp[0]) && f && capk__font_glyph(f, cp[0])) return -1;    /* the text's own */

    const set *all = fonts();
    glyphs best, one;
    best.n = 0;
    for (int i = 0; i < 2 && best.n != 1; i++)          /* the font that has it as one picture, if either does */
        if (all->f[i] && shape(all->f[i], cp, count, &one) && (!best.n || one.n < best.n)) { best = one; picked = i; }
    if (!best.n) return -1;
    capk_font *from = all->f[picked];
    int pen = 0;
    for (int i = 0; i < best.n; i++) {
        const picture *p = c && px > 0 ? get(from, best.g[i], px, color) : NULL;
        if (p) draw(c, p, x + ((pen + 32) >> 6), base, color >> 24);
        pen += (int)(((int64_t)capk__font_units(from, best.g[i]) * px * 64 + from->upem / 2) / from->upem);
    }
    return pen;
}
