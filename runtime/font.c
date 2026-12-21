/* TrueType text: capk reads the font file itself (cmap, hmtx, loca, glyf) and fills each
 * glyph's outline into an anti-aliased mask, kept in a cache, then blends the mask onto the
 * canvas in the text's color. No hinting, no kerning, and a variable font draws its default
 * instance. Every read of the file is bounds-checked: a font is data from outside. */
#include "capk.h"
#include <android/font_matcher.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define MAX_PX 1024                   /* the largest em size drawn, in pixels */
#define MAX_DEPTH 8                   /* composite glyphs inside composite glyphs */
#define MAX_PARTS 1000                /* components in one glyph, all levels together */
#define MAX_SEGS 200000               /* line segments in one glyph's outline */
#define THICKER 30                    /* a thickened font's stems grow by its em over this */
#define SLANT 0.2f                    /* and a slanted one leans this much right for 1 up */
#define CACHE 1024                    /* hash slots; the cache empties at half full */
#define CACHE_BYTES (4 << 20)         /* or when its masks pass 4 MiB */

typedef struct {
    uint16_t id, px;
    int16_t left, top;                /* the mask's top left, from the pen on the baseline */
    uint16_t w, h;
    uint8_t *mask;                    /* NULL for a glyph with nothing to draw */
} glyph;

struct capk_font {
    const uint8_t *d;
    size_t n;
    void *map;                        /* capk_font_file's mapping, to unmap */
    uint32_t glyf, glyf_n, loca, loca_n, hmtx, hmtx_n, cmap;
    int cmap_fmt;                     /* 4 or 12 */
    int upem, loca_long, nglyphs, nhm, ascender, descender, gap;
    int bold, slant;                  /* styles made from the outlines, for want of a file */
    glyph *cache;                     /* CACHE slots, id 0xffff empty */
    int cached;
    size_t bytes;                     /* in the cache's masks */
};

/* ------------------------------------------------------------------ reading */

static uint32_t u8(const capk_font *f, uint64_t at) { return at < f->n ? f->d[at] : 0; }
static uint32_t u16(const capk_font *f, uint64_t at)
{
    return at + 2 <= f->n ? (uint32_t)f->d[at] << 8 | f->d[at + 1] : 0;
}
static int s16(const capk_font *f, uint64_t at) { return (int16_t)u16(f, at); }
static uint32_t u32(const capk_font *f, uint64_t at) { return u16(f, at) << 16 | u16(f, at + 2); }

/* the table with this tag in the font starting at base: its offset and length, 0 if missing
   or past the end of the file */
static uint32_t table(const capk_font *f, uint32_t base, const char *tag, uint32_t *len)
{
    int n = (int)u16(f, (uint64_t)base + 4);
    for (int i = 0; i < n; i++) {
        uint64_t r = (uint64_t)base + 12 + 16 * (uint64_t)i;
        if (r + 16 > f->n) break;
        if (memcmp(f->d + r, tag, 4)) continue;
        uint32_t off = u32(f, r + 8), size = u32(f, r + 12);
        if ((uint64_t)off + size > f->n || size == 0) return 0;
        *len = size;
        return off;
    }
    return 0;
}

/* the best Unicode subtable of cmap: 32-bit (format 12) first, then 16-bit (format 4) */
static int pick_cmap(capk_font *f, uint32_t cmap, uint32_t cmap_n)
{
    int best = 0;
    uint32_t n = u16(f, (uint64_t)cmap + 2);
    for (uint32_t i = 0; i < n && 4 + 8 * (i + 1) <= cmap_n; i++) {
        uint64_t r = (uint64_t)cmap + 4 + 8 * i;
        uint32_t plat = u16(f, r), enc = u16(f, r + 2), off = u32(f, r + 4);
        if (off >= cmap_n) continue;
        uint32_t sub = cmap + off;
        int fmt = (int)u16(f, sub), score = 0;
        if (fmt == 12 && ((plat == 3 && enc == 10) || plat == 0)) score = 4;
        else if (fmt == 4 && ((plat == 3 && enc == 1) || plat == 0)) score = 2;
        if (score > best) { best = score; f->cmap = sub; f->cmap_fmt = fmt; }
    }
    return best;
}

static capk_font *parse(const uint8_t *d, size_t n, int index)
{
    capk_font *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->d = d;
    f->n = n;
    uint32_t base = 0, head_n = 0, hhea_n = 0, maxp_n = 0, cmap_n = 0;
    if (n >= 12 && !memcmp(d, "ttcf", 4)) {               /* a collection: the index-th font */
        if (index < 0 || (uint32_t)index >= u32(f, 8)) goto bad;
        base = u32(f, 12 + 4 * (uint64_t)index);
    } else if (index != 0) goto bad;
    uint32_t ver = u32(f, base);
    if (ver != 0x00010000 && ver != 0x74727565) goto bad;  /* TrueType outlines: 1.0 or 'true' */
    uint32_t head = table(f, base, "head", &head_n), hhea = table(f, base, "hhea", &hhea_n);
    uint32_t maxp = table(f, base, "maxp", &maxp_n), cmap = table(f, base, "cmap", &cmap_n);
    f->hmtx = table(f, base, "hmtx", &f->hmtx_n);
    f->loca = table(f, base, "loca", &f->loca_n);
    f->glyf = table(f, base, "glyf", &f->glyf_n);
    if (!head || head_n < 54 || !hhea || hhea_n < 36 || !maxp || maxp_n < 6 || !cmap ||
        !f->hmtx || !f->loca || !f->glyf)
        goto bad;
    f->upem = (int)u16(f, head + 18);
    f->loca_long = s16(f, head + 50) != 0;
    f->nglyphs = (int)u16(f, maxp + 4);
    f->ascender = s16(f, hhea + 4);
    f->descender = s16(f, hhea + 6);
    f->gap = s16(f, hhea + 8);
    f->nhm = (int)u16(f, hhea + 34);
    if (f->upem < 16 || f->upem > 16384 || f->nglyphs < 1 || f->nhm < 1 ||
        (uint64_t)f->nhm * 4 > f->hmtx_n ||
        (uint64_t)(f->nglyphs + 1) * (f->loca_long ? 4 : 2) > f->loca_n ||
        !pick_cmap(f, cmap, cmap_n))
        goto bad;
    f->cache = malloc(CACHE * sizeof *f->cache);
    if (!f->cache) goto bad;
    for (int i = 0; i < CACHE; i++) f->cache[i].id = 0xffff;
    return f;
bad:
    free(f);
    return NULL;
}

capk_font *capk_font_open(const void *ttf, size_t size)
{
    return ttf ? parse(ttf, size, 0) : NULL;
}

capk_font *capk_font_file(const char *path, int index)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    off_t n = lseek(fd, 0, SEEK_END);
    void *m = n > 0 ? mmap(NULL, (size_t)n, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (m == MAP_FAILED) return NULL;
    capk_font *f = parse(m, (size_t)n, index);
    if (!f) { munmap(m, (size_t)n); return NULL; }
    f->map = m;
    return f;
}

capk_font *capk_font_system(const char *family) { return capk_font_system_style(family, 0, 0); }

capk_font *capk_font_system_style(const char *family, int bold, int italic)
{
    AFontMatcher *m = AFontMatcher_create();
    if (!m) return NULL;
    AFontMatcher_setStyle(m, bold ? 700 : 400, italic != 0);
    const uint16_t a[] = { 'a' };
    AFont *af = AFontMatcher_match(m, family, a, 1, NULL);
    capk_font *f = NULL;
    if (af) {
        const char *path = AFont_getFontFilePath(af);
        f = path ? capk_font_file(path, (int)AFont_getCollectionIndex(af)) : NULL;
        if (f) {
            /* capk draws a variable font's default, upright and regular: no use for the axes */
            int variable = AFont_getAxisCount(af) > 0;
            f->bold = bold && (variable || AFont_getWeight(af) < 600);
            f->slant = italic && (variable || !AFont_isItalic(af));
        }
        if (f) LOGI("font: %s%s%s is %s%s%s", family, bold ? " bold" : "", italic ? " italic" : "", path,
                    f->bold ? ", thickened" : "", f->slant ? ", slanted" : "");
        else LOGE("font: %s is %s, not a TrueType font capk reads", family, path ? path : "?");
        AFont_close(af);
    }
    AFontMatcher_destroy(m);
    return f;
}

static void drop_cache(capk_font *f)
{
    for (int i = 0; i < CACHE; i++) {
        if (f->cache[i].id != 0xffff) free(f->cache[i].mask);
        f->cache[i].id = 0xffff;
    }
    f->cached = 0;
    f->bytes = 0;
}

void capk_font_free(capk_font *f)
{
    if (!f) return;
    drop_cache(f);
    free(f->cache);
    if (f->map) munmap(f->map, f->n);
    free(f);
}

/* the glyph for code point cp, 0 (.notdef) if the font has none */
static int glyph_index(const capk_font *f, uint32_t cp)
{
    uint64_t t = f->cmap;
    uint32_t g = 0;
    if (f->cmap_fmt == 12) {
        uint32_t lo = 0, hi = u32(f, t + 12);
        while (lo < hi) {                              /* groups are sorted by start */
            uint32_t mid = lo + (hi - lo) / 2;
            uint64_t r = t + 16 + 12 * (uint64_t)mid;
            if (r + 12 > f->n) return 0;
            uint32_t start = u32(f, r), end = u32(f, r + 4);
            if (cp < start) hi = mid;
            else if (cp > end) lo = mid + 1;
            else { g = u32(f, r + 8) + (cp - start); break; }
        }
    } else {
        if (cp > 0xffff) return 0;
        uint32_t segs = u16(f, t + 6) / 2, lo = 0, hi = segs;
        uint64_t ends = t + 14, starts = ends + 2 * (uint64_t)segs + 2;
        uint64_t deltas = starts + 2 * (uint64_t)segs, ranges = deltas + 2 * (uint64_t)segs;
        while (lo < hi) {                              /* the first segment ending at or past cp */
            uint32_t mid = lo + (hi - lo) / 2;
            if (u16(f, ends + 2 * (uint64_t)mid) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (lo >= segs) return 0;
        uint32_t start = u16(f, starts + 2 * (uint64_t)lo);
        if (cp < start) return 0;
        uint32_t delta = u16(f, deltas + 2 * (uint64_t)lo);
        uint64_t ro_at = ranges + 2 * (uint64_t)lo;
        uint32_t ro = u16(f, ro_at);
        if (ro == 0) g = (cp + delta) & 0xffff;
        else {
            g = u16(f, ro_at + ro + 2 * (uint64_t)(cp - start));
            if (g) g = (g + delta) & 0xffff;
        }
    }
    return g < (uint32_t)f->nglyphs ? (int)g : 0;
}

int capk_font_has(const capk_font *f, unsigned cp) { return f && glyph_index(f, cp) != 0; }

/* glyph g's advance, in font units */
static int advance(const capk_font *f, int g)
{
    int i = g < f->nhm ? g : f->nhm - 1;
    int w = (int)u16(f, f->hmtx + 4 * (uint64_t)i);
    return f->bold && w ? w + f->upem / THICKER : w;
}

/* glyph g's bytes in glyf: 0 if it has none (a space) or they are out of range */
static uint32_t glyph_data(const capk_font *f, int g, uint32_t *len)
{
    uint64_t a, b;
    if (f->loca_long) {
        a = u32(f, f->loca + 4 * (uint64_t)g);
        b = u32(f, f->loca + 4 * (uint64_t)g + 4);
    } else {
        a = 2 * (uint64_t)u16(f, f->loca + 2 * (uint64_t)g);
        b = 2 * (uint64_t)u16(f, f->loca + 2 * (uint64_t)g + 2);
    }
    if (b <= a || b > f->glyf_n || b - a < 10) return 0;
    *len = (uint32_t)(b - a);
    return f->glyf + (uint32_t)a;
}

/* ------------------------------------------------------------------ outlines */

typedef struct { float x0, y0, x1, y1; } seg;
typedef struct {
    seg *s;
    int n, cap, parts;
    float px_per_unit;
} outline;

typedef struct { float a, b, c, d, e, f; } xform;  /* x' = ax + cy + e, y' = bx + dy + f */

static void add_line(outline *o, float x0, float y0, float x1, float y1)
{
    if (y0 == y1 || o->n < 0) return;                  /* level lines add no coverage */
    if (o->n == o->cap) {
        int cap = o->cap ? o->cap * 2 : 256;
        seg *s = cap <= MAX_SEGS ? realloc(o->s, (size_t)cap * sizeof *s) : NULL;
        if (!s) { o->n = -1; return; }                 /* too many: the glyph draws nothing */
        o->s = s;
        o->cap = cap;
    }
    o->s[o->n++] = (seg){ x0, y0, x1, y1 };
}

/* a quadratic Bézier as lines, few enough that each stays within 1/10 pixel of the curve */
static void add_quad(outline *o, float x0, float y0, float cx, float cy, float x1, float y1)
{
    float dx = x0 - 2 * cx + x1, dy = y0 - 2 * cy + y1;
    float dev = sqrtf(dx * dx + dy * dy) / 4;          /* how far the middle is from the chord */
    int n = 1 + (int)sqrtf(dev * 10);
    if (n > 32) n = 32;
    float px = x0, py = y0;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float x = u * u * x0 + 2 * u * t * cx + t * t * x1;
        float y = u * u * y0 + 2 * u * t * cy + t * t * y1;
        add_line(o, px, py, x, y);
        px = x;
        py = y;
    }
}

/* font units to pixels, y down from the baseline */
static void place_pt(const outline *o, const xform *m, int x, int y, float *px, float *py)
{
    *px = (m->a * x + m->c * y + m->e) * o->px_per_unit;
    *py = -(m->b * x + m->d * y + m->f) * o->px_per_unit;
}

static void simple_glyph(const capk_font *f, uint64_t at, uint64_t end, int contours,
                         const xform *m, outline *o)
{
    uint64_t ends = at + 10;
    uint64_t p = ends + 2 * (uint64_t)contours;
    if (contours == 0 || p + 2 > end) return;
    int npts = (int)u16(f, p - 2) + 1;
    p += 2 + u16(f, p);                                /* past the instructions */
    uint8_t *flag = malloc((size_t)npts);
    int *xs = malloc((size_t)npts * sizeof *xs), *ys = malloc((size_t)npts * sizeof *ys);
    if (!flag || !xs || !ys) goto out;
    for (int i = 0; i < npts;) {                       /* flags, with repeats */
        if (p >= end) goto out;
        uint8_t fl = (uint8_t)u8(f, p++);
        int rep = 1;
        if (fl & 8) { if (p >= end) goto out; rep += (int)u8(f, p++); }
        while (rep-- && i < npts) flag[i++] = fl;
    }
    for (int k = 0; k < 2; k++) {                      /* x, then y: deltas */
        int *v = k ? ys : xs, cur = 0, shrt = k ? 4 : 2, same = k ? 32 : 16;
        for (int i = 0; i < npts; i++) {
            if (flag[i] & shrt) {
                if (p >= end) goto out;
                int dv = (int)u8(f, p++);
                cur += flag[i] & same ? dv : -dv;
            } else if (!(flag[i] & same)) {
                if (p + 2 > end) goto out;
                cur += s16(f, p);
                p += 2;
            }
            v[i] = cur;
        }
    }
    int first = 0;
    for (int c = 0; c < contours; c++) {
        int last = (int)u16(f, ends + 2 * (uint64_t)c);
        if (last < first || last >= npts) break;
        int n = last - first + 1;
        /* start at an on-curve point and go round to it; with none, start halfway between
           the first two points and go round all of them */
        int s0 = -1;
        for (int i = 0; i < n && s0 < 0; i++) if (flag[first + i] & 1) s0 = i;
        float sx, sy, cx = 0, cy = 0, x, y;
        int off = 0, steps = n - 1;
        if (s0 >= 0) place_pt(o, m, xs[first + s0], ys[first + s0], &sx, &sy);
        else {
            float ax, ay, bx, by;
            place_pt(o, m, xs[first], ys[first], &ax, &ay);
            place_pt(o, m, xs[first + (n > 1)], ys[first + (n > 1)], &bx, &by);
            sx = (ax + bx) / 2;
            sy = (ay + by) / 2;
            s0 = 0;
            steps = n;
        }
        float lx = sx, ly = sy;                        /* the last on-curve point */
        for (int k = 1; k <= steps; k++) {
            int i = first + (s0 + k) % n;
            place_pt(o, m, xs[i], ys[i], &x, &y);
            if (flag[i] & 1) {
                if (off) add_quad(o, lx, ly, cx, cy, x, y);
                else add_line(o, lx, ly, x, y);
                lx = x; ly = y; off = 0;
            } else {
                if (off) {                             /* two off-curve: on-curve between them */
                    float mx = (cx + x) / 2, my = (cy + y) / 2;
                    add_quad(o, lx, ly, cx, cy, mx, my);
                    lx = mx; ly = my;
                }
                cx = x; cy = y; off = 1;
            }
        }
        if (off) add_quad(o, lx, ly, cx, cy, sx, sy);  /* close the contour */
        else add_line(o, lx, ly, sx, sy);
        first = last + 1;
    }
out:
    free(flag);
    free(xs);
    free(ys);
}

static float f2dot14(const capk_font *f, uint64_t at) { return s16(f, at) / 16384.0f; }

static void glyph_outline(const capk_font *f, int g, const xform *m, int depth, outline *o)
{
    uint32_t len;
    uint64_t at = glyph_data(f, g, &len);
    if (!at || depth > MAX_DEPTH || ++o->parts > MAX_PARTS) return;
    uint64_t end = at + len;
    int contours = s16(f, at);
    if (contours >= 0) { simple_glyph(f, at, end, contours, m, o); return; }
    uint64_t p = at + 10;
    for (;;) {                                         /* a composite: its parts, transformed */
        if (p + 4 > end) return;
        uint32_t fl = u16(f, p), part = u16(f, p + 2);
        p += 4;
        float dx = 0, dy = 0;
        if (fl & 1) {                                  /* words */
            if (fl & 2) { dx = (float)s16(f, p); dy = (float)s16(f, p + 2); }
            p += 4;
        } else {
            if (fl & 2) { dx = (float)(int8_t)u8(f, p); dy = (float)(int8_t)u8(f, p + 1); }
            p += 2;
        }
        float a = 1, b = 0, c = 0, d = 1;
        if (fl & 8) { a = d = f2dot14(f, p); p += 2; }
        else if (fl & 0x40) { a = f2dot14(f, p); d = f2dot14(f, p + 2); p += 4; }
        else if (fl & 0x80) {
            a = f2dot14(f, p); b = f2dot14(f, p + 2);
            c = f2dot14(f, p + 4); d = f2dot14(f, p + 6);
            p += 8;
        }
        if (p > end) return;
        if (fl & 0x800) {                              /* SCALED_COMPONENT_OFFSET */
            float ex = a * dx + c * dy, ey = b * dx + d * dy;
            dx = ex; dy = ey;
        }
        /* m after the part's own transform */
        xform t = {
            m->a * a + m->c * b, m->b * a + m->d * b,
            m->a * c + m->c * d, m->b * c + m->d * d,
            m->a * dx + m->c * dy + m->e, m->b * dx + m->d * dy + m->f,
        };
        if (part < (uint32_t)f->nglyphs) glyph_outline(f, (int)part, &t, depth + 1, o);
        if (!(fl & 0x20)) return;                      /* MORE_COMPONENTS */
    }
}

/* ------------------------------------------------------------------ filling */

/* Signed area coverage (the font-rs method): each line adds, to the cells of each row it
   crosses, the area to its right that it covers, signed by its direction; a running sum along
   the row is then the winding coverage of each pixel. acc is h rows of w + 2 floats. */
static void fill_line(float *acc, int w, int h, seg l)
{
    float dir = 1;
    if (l.y0 > l.y1) { dir = -1; seg t = { l.x1, l.y1, l.x0, l.y0 }; l = t; }
    if (!(l.y1 > l.y0) || l.y1 <= 0 || l.y0 >= h) return;    /* level after rounding, or NaN */
    float dxdy = (l.x1 - l.x0) / (l.y1 - l.y0), x = l.x0;
    if (!isfinite(dxdy) || !isfinite(x)) return;
    if (l.y0 < 0) { x -= l.y0 * dxdy; l.y0 = 0; }
    if (l.y1 > h) l.y1 = (float)h;
    int stride = w + 2;
    for (int y = (int)l.y0; y < h && y < l.y1; y++) {
        float *row = acc + (size_t)y * stride;
        float top = y > l.y0 ? (float)y : l.y0, bot = y + 1 < l.y1 ? (float)(y + 1) : l.y1;
        float dy = bot - top, xnext = x + dxdy * dy, d = dy * dir;
        float a = x < xnext ? x : xnext, b = x < xnext ? xnext : x;
        if (!(a >= 0)) a = 0;                          /* also catches NaN */
        if (!(b <= w)) b = (float)w;
        if (!(a <= b)) a = b;
        float af = floorf(a), bc = ceilf(b);
        int ai = (int)af, bi = (int)bc;
        if (bi <= ai + 1) {                            /* within one cell */
            float mid = (a + b) / 2 - af;
            row[ai] += d - d * mid;
            row[ai + 1] += d * mid;
        } else {
            float s = 1 / (b - a), a0f = a - af, a0 = 0.5f * s * (1 - a0f) * (1 - a0f);
            float b1f = b - bc + 1, am = 0.5f * s * b1f * b1f;
            row[ai] += d * a0;
            if (bi == ai + 2) row[ai + 1] += d * (1 - a0 - am);
            else {
                float a1 = s * (1.5f - a0f);
                row[ai + 1] += d * (a1 - a0);
                for (int i = ai + 2; i < bi - 1; i++) row[i] += d * s;
                float a2 = a1 + (bi - ai - 3) * s;
                row[bi - 1] += d * (1 - a2 - am);
            }
            row[bi] += d * am;
        }
        x = xnext;
    }
}

/* each pixel of the row m becomes the darkest of itself and those up to by pixels left of it,
   the last of them in part */
static void thicken(uint8_t *m, int w, float by)
{
    int whole = (int)by;
    float part = by - (float)whole;
    for (int x = w - 1; x >= 0; x--) {
        int v = m[x];
        for (int k = 1; k <= whole + 1 && k <= x; k++) {
            int u = k <= whole ? m[x - k] : (int)((float)m[x - k] * part);
            if (u > v) v = u;
        }
        m[x] = (uint8_t)v;
    }
}

/* glyph g at px, from the cache or rasterized into it; NULL if out of memory */
static const glyph *get_glyph(capk_font *f, int g, int px)
{
    uint32_t h = ((uint32_t)g * 2654435761u ^ (uint32_t)px * 40503u) % CACHE;
    while (f->cache[h].id != 0xffff) {
        if (f->cache[h].id == g && f->cache[h].px == px) return &f->cache[h];
        h = (h + 1) % CACHE;
    }
    if (f->cached >= CACHE / 2 || f->bytes > CACHE_BYTES) {   /* full: start again */
        drop_cache(f);
        return get_glyph(f, g, px);
    }
    glyph gl = { (uint16_t)g, (uint16_t)px, 0, 0, 0, 0, NULL };
    outline o = { NULL, 0, 0, 0, (float)px / f->upem };
    xform id = { 1, 0, f->slant ? SLANT : 0, 1, 0, 0 };
    glyph_outline(f, g, &id, 0, &o);
    float more = f->bold ? (float)px / THICKER : 0;    /* each pixel also covers this far right */
    if (o.n > 0) {
        float x0 = o.s[0].x0, x1 = x0, y0 = o.s[0].y0, y1 = y0;
        for (int i = 0; i < o.n; i++) {
            seg s = o.s[i];
            x0 = fminf(x0, fminf(s.x0, s.x1)); x1 = fmaxf(x1, fmaxf(s.x0, s.x1));
            y0 = fminf(y0, fminf(s.y0, s.y1)); y1 = fmaxf(y1, fmaxf(s.y0, s.y1));
        }
        float lim = 4.0f * px + 64;                    /* a glyph far past its em: not drawn */
        if (x0 > -lim && x1 < lim && y0 > -lim && y1 < lim) {
            int l = (int)floorf(x0), t = (int)floorf(y0);
            int w = (int)ceilf(x1 + more) - l, hh = (int)ceilf(y1) - t;
            float *acc = w > 0 && hh > 0 ? calloc((size_t)(w + 2) * hh, sizeof *acc) : NULL;
            uint8_t *mask = acc ? malloc((size_t)w * hh) : NULL;
            if (mask) {
                for (int i = 0; i < o.n; i++) {
                    seg s = o.s[i];
                    fill_line(acc, w, hh, (seg){ s.x0 - l, s.y0 - t, s.x1 - l, s.y1 - t });
                }
                for (int y = 0; y < hh; y++) {
                    float sum = 0, *row = acc + (size_t)y * (w + 2);
                    for (int x = 0; x < w; x++) {
                        sum += row[x];
                        float v = fabsf(sum);
                        mask[(size_t)y * w + x] = (uint8_t)(v >= 1 ? 255 : v * 255 + 0.5f);
                    }
                    if (f->bold) thicken(mask + (size_t)y * w, w, more);
                }
                gl.left = (int16_t)l; gl.top = (int16_t)t;
                gl.w = (uint16_t)w; gl.h = (uint16_t)hh;
                gl.mask = mask;
                f->bytes += (size_t)w * hh;
            }
            free(acc);
        }
    }
    free(o.s);
    f->cache[h] = gl;
    f->cached++;
    return &f->cache[h];
}

/* ------------------------------------------------------------------ text */

static int clamp_px(int px) { return px < 1 ? 0 : px > MAX_PX ? MAX_PX : px; }
static int units(const capk_font *f, int v, int px)
{
    int64_t t = (int64_t)v * px;
    return (int)((t >= 0 ? t + f->upem / 2 : t - f->upem / 2) / f->upem);
}

/* without a font, the 5x7 one at this scale, a font pixel below the top of the line */
static int old_scale(int px) { return px / 9 > 1 ? px / 9 : 1; }

int capk_font_ascent(capk_font *f, int px)
{
    return f ? units(f, f->ascender, clamp_px(px)) : 8 * old_scale(px);
}

int capk_font_line(capk_font *f, int px)
{
    if (!f) return CAPK_LINE * old_scale(px);
    px = clamp_px(px);
    int gap = f->gap > 0 ? f->gap : 0;
    return units(f, f->ascender, px) + units(f, -f->descender, px) + units(f, gap, px);
}

int capk_font_advance(const capk_font *f, int px, unsigned cp)
{
    if (cp < 0x20 || cp == 0x7f) return 0;             /* controls draw nothing */
    if (!f) return 6 * 64 * old_scale(px);
    px = clamp_px(px);
    return (int)(((int64_t)advance(f, glyph_index(f, cp)) * px * 64 + f->upem / 2) / f->upem);
}

/* the bytes from s to e (e NULL: to the end) at x, y; the advance in pixels */
static int run(capk_canvas *c, capk_font *f, int x, int y, int px, uint32_t color,
               const char *s, const char *e)
{
    if (f && !(px = clamp_px(px))) return 0;
    int base = y + capk_font_ascent(f, px), old = old_scale(px);
    int64_t pen = 0;                                   /* in 1/64 pixel */
    while (*s && (!e || s < e)) {
        unsigned cp = capk_utf8_next(&s);
        int adv = capk_font_advance(f, px, cp), at = x + (int)((pen + 32) >> 6);
        if (c && adv && !f) {
            char one[5] = { 0 };
            capk_utf8_put(one, cp);
            capk__text(c, at, base - 7 * old, old, color, one);
        } else if (c && f && cp >= 0x20 && cp != 0x7f) {
            const glyph *gl = get_glyph(f, glyph_index(f, cp), px);
            if (gl && gl->mask)
                capk__alpha_draw(c, gl->mask, gl->w, gl->h, at + gl->left, base + gl->top, color);
        }
        pen += adv;
    }
    return (int)((pen + 32) >> 6);
}

/* a text, for a screen reader: s up to e, or all of it (NULL) */
static void tell(capk_canvas *c, capk_box b, const char *s, const char *e)
{
    if (capk__access && c) capk__access->text(c, b, s, e ? (size_t)(e - s) : strlen(s));
}

int capk_font_text(capk_canvas *c, capk_font *f, int x, int y, int px, uint32_t color,
                   const char *s)
{
    int w = run(c, f, x, y, px, color, s, NULL);
    tell(c, (capk_box){ x, y, w, capk_font_line(f, px) }, s, NULL);
    return w;
}

int capk_font_width(capk_font *f, int px, const char *s)
{
    return run(NULL, f, 0, 0, px, 0, s, NULL);
}

int capk_font_cut(capk_canvas *c, capk_font *f, int x, int y, int w, int px, uint32_t color,
                  const char *s)
{
    int dots = capk_font_width(f, px, "...");
    const char *end = s, *fits = s;                    /* fits: so much does, with the dots */
    if (capk__access && c) tell(c, (capk_box){ x, y, w, capk_font_line(f, px) }, s, strchr(s, '\n'));
    for (int64_t pen = 0; *end && *end != '\n'; ) {
        pen += capk_font_advance(f, px, capk_utf8_next(&end));
        int so_far = (int)((pen + 32) >> 6);
        if (so_far > w) {
            int k = run(c, f, x, y, px, color, s, fits);
            return k + run(c, f, x + k, y, px, color, "...", NULL);
        }
        if (so_far + dots <= w) fits = end;
    }
    return run(c, f, x, y, px, color, s, end);
}

int capk_font_break(capk_font *f, int px, int w, const char *s, int from, int end)
{
    int fit = from;                                    /* past the last space so far */
    int64_t pen = 0;
    for (int at = from; at < end; ) {
        const char *p = s + at;
        unsigned cp = capk_utf8_next(&p);
        int next = (int)(p - s);
        pen += capk_font_advance(f, px, cp);
        if (cp != ' ' && (pen + 32) >> 6 > w) return fit > from ? fit : at > from ? at : next;
        if (cp == ' ') fit = next;
        at = next;
    }
    return end;
}

const char *capk_font_wrap(capk_canvas *c, capk_font *f, capk_box b, int px, uint32_t color,
                           const char *s, int *cx, int *cy)
{
    int lh = capk_font_line(f, px), right = b.x + b.w, bottom = b.y + b.h;
    int x = b.x, y = b.y, sp = run(NULL, f, 0, 0, px, 0, " ", NULL);
    const char *all = s;
#define FITS_LINE (lh > 0 && y + lh <= bottom)
#define NEWLINE (x = b.x, y += lh)
    while (*s && FITS_LINE) {
        if (*s == '\n') { s++; NEWLINE; continue; }
        if (*s == ' ') {                     /* a space at the end of a line is dropped */
            s++;
            if (x + sp <= right) x += sp;
            else NEWLINE;
            continue;
        }
        const char *e = s;                   /* a word: up to the next space or newline */
        while (*e && *e != ' ' && *e != '\n') e++;
        int w = run(NULL, f, 0, 0, px, 0, s, e);
        if (x > b.x && x + w > right) { NEWLINE; continue; }   /* wrap before it */
        if (x + w <= right) {
            x += run(c, f, x, y, px, color, s, e);
            s = e;
            continue;
        }
        while (s < e && FITS_LINE) {         /* a word wider than the box breaks anywhere */
            const char *q = s;
            capk_utf8_next(&q);
            int cw = run(NULL, f, 0, 0, px, 0, s, q);
            if (x > b.x && x + cw > right) { NEWLINE; continue; }
            x += run(c, f, x, y, px, color, s, q);
            s = q;
        }
    }
#undef FITS_LINE
#undef NEWLINE
    tell(c, (capk_box){ b.x, b.y, b.w, y + (x > b.x ? lh : 0) - b.y }, all, s);
    if (cx) *cx = x;
    if (cy) *cy = y;
    return s;
}
