/* Text in the phone's fonts: capk reads the font file itself (cmap, hmtx, loca, glyf; CFF: cff.c) and fills each
 * glyph's outline into an anti-aliased mask, kept in a cache, then blends the mask onto the
 * canvas in the text's color. No hinting, no kerning, and a variable font draws its default
 * instance. Emoji come from the phone's own color font (emoji.c). Every read of the file is
 * bounds-checked: a font is data from outside. */
#include "font.h"
#include <android/font_matcher.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/system_properties.h>
#include <unistd.h>

#define MAX_PX 1024                   /* the largest em size drawn, in pixels */
#define MAX_DEPTH 8                   /* composite glyphs inside composite glyphs */
#define MAX_PARTS 1000                /* components in one glyph, all levels together */
#define MAX_SEGS 200000               /* line segments in one glyph's outline */
#define THICKER 30                    /* a thickened font's stems grow by its em over this */
#define SLANT 0.2f                    /* and a slanted one leans this much right for 1 up */
#define CACHE 1024                    /* hash slots; the cache empties at half full */
#define CJK_CACHE 4096                /* a page of Chinese has many more different ones than one of English */
#define CACHE_BYTES (8 << 20)         /* or when its masks pass 8 MiB */

/* ------------------------------------------------------------------ reading */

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

static capk_font *parse(const uint8_t *d, size_t n, int index, int color)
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
    if (ver != 0x00010000 && ver != 0x74727565 && ver != 0x4f54544f) goto bad;       /* 1.0, 'true' or 'OTTO' */
    uint32_t head = table(f, base, "head", &head_n), hhea = table(f, base, "hhea", &hhea_n);
    uint32_t maxp = table(f, base, "maxp", &maxp_n), cmap = table(f, base, "cmap", &cmap_n);
    f->hmtx = table(f, base, "hmtx", &f->hmtx_n);
    f->loca = table(f, base, "loca", &f->loca_n);
    f->glyf = table(f, base, "glyf", &f->glyf_n);
    uint32_t cff_n = 0, cff = table(f, base, "CFF2", &cff_n), two = cff != 0;
    if (!cff) cff = table(f, base, "CFF ", &cff_n);
    if (f->glyf && f->loca) cff = 0;
    if (cff && !capk__cff_open(f, cff, cff_n, (int)two)) goto bad;
    if (!head || head_n < 54 || !hhea || hhea_n < 36 || !maxp || maxp_n < 6 || !cmap ||
        !f->hmtx || ((!f->loca || !f->glyf) && !cff && !color))
        goto bad;
    if (color) {
        uint32_t some;
        f->gsub = table(f, base, "GSUB", &some);
        f->colr = table(f, base, "COLR", &some);
        f->cpal = table(f, base, "CPAL", &some);
        f->sbix = table(f, base, "sbix", &some);
        f->cblc = table(f, base, "CBLC", &some);
        f->cbdt = table(f, base, "CBDT", &f->cbdt_n);
    }
    f->upem = (int)u16(f, head + 18);
    f->loca_long = s16(f, head + 50) != 0;
    f->nglyphs = (int)u16(f, maxp + 4);
    f->ascender = s16(f, hhea + 4);
    f->descender = s16(f, hhea + 6);
    f->gap = s16(f, hhea + 8);
    f->nhm = (int)u16(f, hhea + 34);
    if (f->upem < 16 || f->upem > 16384 || f->nglyphs < 1 || f->nhm < 1 ||
        (uint64_t)f->nhm * 4 > f->hmtx_n ||
        (f->loca && (uint64_t)(f->nglyphs + 1) * (f->loca_long ? 4 : 2) > f->loca_n) ||
        !pick_cmap(f, cmap, cmap_n))
        goto bad;
    f->slots = cff ? CJK_CACHE : CACHE;
    f->cache = malloc((size_t)f->slots * sizeof *f->cache);
    if (!f->cache) goto bad;
    for (int i = 0; i < f->slots; i++) f->cache[i].id = 0xffff;
    return f;
bad:
    free(f);
    return NULL;
}

capk_font *capk_font_open(const void *ttf, size_t size)
{
    return ttf ? parse(ttf, size, 0, 0) : NULL;
}

capk_font *capk__font_file(const char *path, int index, int color)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    off_t n = lseek(fd, 0, SEEK_END);
    void *m = n > 0 ? mmap(NULL, (size_t)n, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (m == MAP_FAILED) return NULL;
    capk_font *f = parse(m, (size_t)n, index, color);
    if (!f) { munmap(m, (size_t)n); return NULL; }
    f->map = m;
    return f;
}

capk_font *capk_font_file(const char *path, int index) { return capk__font_file(path, index, 0); }

capk_font *capk_font_system(const char *family) { return capk_font_system_style(family, 0, 0); }

/* the font file that af names, in the style asked for (1 bold, 2 italic), or NULL */
static capk_font *open_matched(const AFont *af, int style)
{
    const char *path = AFont_getFontFilePath(af);
    capk_font *f = path ? capk_font_file(path, (int)AFont_getCollectionIndex(af)) : NULL;
    if (!f) { LOGE("font: %s is not a font capk reads", path ? path : "?"); return NULL; }
    /* capk draws a variable font's default, upright and regular: no use for the axes */
    int variable = AFont_getAxisCount(af) > 0;
    f->bold = (style & 1) && (variable || AFont_getWeight(af) < 600);
    f->slant = (style & 2) && (variable || !AFont_isItalic(af));
    return f;
}

static const char *const families[] = { "sans-serif", "serif", "monospace" };

capk_font *capk_font_system_style(const char *family, int bold, int italic)
{
    AFontMatcher *m = AFontMatcher_create();
    if (!m) return NULL;
    AFontMatcher_setStyle(m, bold ? 700 : 400, italic != 0);
    const uint16_t a[] = { 'a' };
    AFont *af = AFontMatcher_match(m, family, a, 1, NULL);
    capk_font *f = NULL;
    if (af) {
        f = open_matched(af, (bold != 0) | (italic != 0) << 1);
        if (f) {
            for (int i = 0; i < 3; i++) if (!strcmp(family, families[i])) f->family = i;
            f->style = (bold != 0) | (italic != 0) << 1;
            LOGI("font: %s%s%s is %s%s%s", family, bold ? " bold" : "", italic ? " italic" : "", AFont_getFontFilePath(af),
                 f->bold ? ", thickened" : "", f->slant ? ", slanted" : "");
        }
        AFont_close(af);
    }
    AFontMatcher_destroy(m);
    return f;
}

static void drop_cache(capk_font *f)
{
    for (int i = 0; i < f->slots; i++) {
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
int capk__font_glyph(const capk_font *f, uint32_t cp)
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

int capk_font_has(const capk_font *f, unsigned cp) { return f && capk__font_glyph(f, cp) != 0; }

int capk__font_units(const capk_font *f, int g)
{
    int i = g < f->nhm ? g : f->nhm - 1;
    int w = (int)u16(f, f->hmtx + 4 * (uint64_t)i);
    return f->bold && w ? w + f->upem / THICKER : w;
}

/* glyph g's bytes in glyf: 0 if it has none (a space) or they are out of range */
static uint32_t glyph_data(const capk_font *f, int g, uint32_t *len)
{
    uint64_t a, b;
    if (!f->glyf || !f->loca) return 0;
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

void capk__font_line(outline *o, float x0, float y0, float x1, float y1)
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
        capk__font_line(o, px, py, x, y);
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
                else capk__font_line(o, lx, ly, x, y);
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
        else capk__font_line(o, lx, ly, sx, sy);
        first = last + 1;
    }
out:
    free(flag);
    free(xs);
    free(ys);
}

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

void capk__font_outline(const capk_font *f, int g, const xform *m, outline *o)
{
    if (f->cff.n) capk__cff_outline(f, g, m, o);
    else glyph_outline(f, g, m, 0, o);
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
        if (!(b >= 0)) b = 0;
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

/* The same for a line that may leave the box: what is left of it covers all of a row and what is
   right of it nothing, so those parts go straight up and down its sides. */
static void fill_inside(float *acc, int w, int h, seg l)
{
    const float side[2] = { 0, (float)w };
    for (int i = 0; i < 2; i++) {
        float x = side[i], out0 = i ? l.x0 - x : x - l.x0, out1 = i ? l.x1 - x : x - l.x1;
        if (out0 > 0 && out1 > 0) { l.x0 = l.x1 = x; break; }
        if (!(out0 > 0) && !(out1 > 0)) continue;
        float y = l.y0 + (l.y1 - l.y0) * (x - l.x0) / (l.x1 - l.x0);
        seg part = out0 > 0 ? (seg){ x, l.y0, x, y } : (seg){ x, y, x, l.y1 };
        fill_line(acc, w, h, part);
        if (out0 > 0) { l.x0 = x; l.y0 = y; }
        else { l.x1 = x; l.y1 = y; }
    }
    fill_line(acc, w, h, l);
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

int capk__font_bounds(const outline *o, float limit, int *left, int *top, int *right, int *bottom)
{
    if (o->n <= 0) return 0;
    float x0 = o->s[0].x0, x1 = x0, y0 = o->s[0].y0, y1 = y0;
    for (int i = 0; i < o->n; i++) {
        seg s = o->s[i];
        x0 = fminf(x0, fminf(s.x0, s.x1)); x1 = fmaxf(x1, fmaxf(s.x0, s.x1));
        y0 = fminf(y0, fminf(s.y0, s.y1)); y1 = fmaxf(y1, fmaxf(s.y0, s.y1));
    }
    if (!(x0 > -limit && x1 < limit && y0 > -limit && y1 < limit)) return 0;
    *left = (int)floorf(x0); *right = (int)ceilf(x1);
    *top = (int)floorf(y0); *bottom = (int)ceilf(y1);
    return 1;
}

uint8_t *capk__font_fill(const outline *o, int left, int top, int w, int h)
{
    float *acc = w > 0 && h > 0 ? calloc((size_t)(w + 2) * h, sizeof *acc) : NULL;
    uint8_t *mask = acc ? malloc((size_t)w * h) : NULL;
    for (int i = 0; mask && i < o->n; i++) {
        seg s = o->s[i];
        fill_inside(acc, w, h, (seg){ s.x0 - left, s.y0 - top, s.x1 - left, s.y1 - top });
    }
    for (int y = 0; mask && y < h; y++) {
        float sum = 0, *row = acc + (size_t)y * (w + 2);
        for (int x = 0; x < w; x++) {
            sum += row[x];
            float v = fabsf(sum);
            mask[(size_t)y * w + x] = (uint8_t)(v >= 1 ? 255 : v * 255 + 0.5f);
        }
    }
    free(acc);
    return mask;
}

/* glyph g at px, from the cache or rasterized into it; NULL if out of memory */
static const glyph *get_glyph(capk_font *f, int g, int px)
{
    uint32_t h = ((uint32_t)g * 2654435761u ^ (uint32_t)px * 40503u) % (uint32_t)f->slots;
    while (f->cache[h].id != 0xffff) {
        if (f->cache[h].id == g && f->cache[h].px == px) return &f->cache[h];
        h = (h + 1) % (uint32_t)f->slots;
    }
    if (f->cached >= f->slots / 2 || f->bytes > CACHE_BYTES) {   /* full: start again */
        drop_cache(f);
        return get_glyph(f, g, px);
    }
    glyph gl = { (uint16_t)g, (uint16_t)px, 0, 0, 0, 0, NULL };
    outline o = { NULL, 0, 0, 0, (float)px / f->upem };
    xform id = { 1, 0, f->slant ? SLANT : 0, 1, 0, 0 };
    capk__font_outline(f, g, &id, &o);
    float more = f->bold ? (float)px / THICKER : 0;    /* each pixel also covers this far right */
    int l, t, r, b;                                    /* a glyph far past its em is not drawn */
    if (capk__font_bounds(&o, 4.0f * px + 64, &l, &t, &r, &b)) {
        int w = r + (int)ceilf(more) - l, hh = b - t;
        gl.mask = capk__font_fill(&o, l, t, w, hh);
        if (gl.mask) {
            for (int y = 0; f->bold && y < hh; y++) thicken(gl.mask + (size_t)y * w, w, more);
            gl.left = (int16_t)l; gl.top = (int16_t)t;
            gl.w = (uint16_t)w; gl.h = (uint16_t)hh;
            f->bytes += (size_t)w * hh;
        }
    }
    free(o.s);
    f->cache[h] = gl;
    f->cached++;
    return &f->cache[h];
}

/* ------------------------------------------------------------------ characters the font lacks */

/* The phone has other fonts for those: Chinese, Japanese and Korean, Thai, arrows and signs. Which
   one is for the font matcher to say, as for the system's own text. Any thread may ask, so what is
   found is only added to, in one step each: the fonts, and for a character which of them it was. */
#define MAX_FAR 48
#define SEEN_BITS 14
static capk_font *far_fonts[MAX_FAR];
static uint32_t seen[1 << SEEN_BITS];                            /* the character << 11, the style << 6, and the font + 1 (0: none) */

/* the scripts whose letters join, move or run from right to left: letter by letter they would be
   wrong, not just plain, so they stay boxes */
static int needs_shaping(unsigned cp)
{
    return (cp >= 0x590 && cp <= 0xdff) || (cp >= 0xf00 && cp <= 0x109f) || (cp >= 0x1700 && cp <= 0x18af) ||
           (cp >= 0x1900 && cp <= 0x1c4f) || (cp >= 0xa800 && cp <= 0xa8ff) || (cp >= 0xa980 && cp <= 0xaaff) ||
           (cp >= 0xabc0 && cp <= 0xabff) || (cp >= 0xfb1d && cp <= 0xfdff) || (cp >= 0xfe70 && cp <= 0xfefe) ||
           (cp >= 0x10800 && cp <= 0x11fff) || (cp >= 0x1e800 && cp <= 0x1eeff);
}

/* the place in far_fonts of the font that af names, opened if it is new: -1 if there is none */
static int keep_far(const AFont *af, int family, int style)
{
    const char *path = AFont_getFontFilePath(af);
    uint64_t key = 14695981039346656037u;              /* FNV-1a of what tells it from the others */
    if (!path) return -1;
    for (const char *p = path; *p; p++) key = (key ^ (unsigned char)*p) * 1099511628211u;
    key = (key ^ (uint64_t)AFont_getCollectionIndex(af)) * 1099511628211u;
    key = (key ^ (uint64_t)(family << 2 | style)) * 1099511628211u;
    capk_font *mine = NULL;
    for (int i = 0; i < MAX_FAR; i++) {
        capk_font *f = GET(&far_fonts[i]);
        if (!f) {
            if (!mine && !(mine = open_matched(af, style))) return -1;
            mine->key = key;
            if (__atomic_compare_exchange_n(&far_fonts[i], &f, mine, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                LOGI("font: and %s", path);
                return i;
            }                                          /* another thread put one there: f */
        }
        if (f->key == key) { capk_font_free(mine); return i; }
    }
    capk_font_free(mine);
    return -1;
}

/* the font for cp, which f (NULL: the 5x7 one) lacks: NULL if the phone has none either */
static capk_font *far_font(const capk_font *f, unsigned cp)
{
    if (cp < 0x80 || needs_shaping(cp)) return NULL;
    int family = f ? f->family : 0, style = f ? f->style : 0, at = -1;
    uint32_t want = (uint32_t)cp << 11 | (uint32_t)(family << 2 | style) << 6, *slot = &seen[want * 2654435761u >> (32 - SEEN_BITS)];
    uint32_t v = GET(slot);
    if ((v & ~63u) == want) return v & 63 ? far_fonts[(v & 63) - 1] : NULL;
    uint16_t text[2] = { (uint16_t)cp, 0 };
    if (cp >= 0x10000) { text[0] = (uint16_t)(0xd7c0 + (cp >> 10)); text[1] = (uint16_t)(0xdc00 | (cp & 0x3ff)); }
    char locale[128] = { 0 };                          /* a Chinese character's shape is not the same in Japan */
    AFontMatcher *m = AFontMatcher_create();
    if (!m) return NULL;
    AFontMatcher_setStyle(m, style & 1 ? 700 : 400, (style & 2) != 0);
    if (__system_property_get("persist.sys.locale", locale) > 0 || __system_property_get("ro.product.locale", locale) > 0)
        AFontMatcher_setLocales(m, locale);
    AFont *af = AFontMatcher_match(m, families[family], text, cp >= 0x10000 ? 2 : 1, NULL);
    if (af) {
        at = keep_far(af, family, style);
        if (at >= 0 && !capk__font_glyph(far_fonts[at], cp)) at = -1;
        AFont_close(af);
    }
    AFontMatcher_destroy(m);
    PUT(slot, want | (uint32_t)(at + 1));
    return at >= 0 ? far_fonts[at] : NULL;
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

static int blank(unsigned cp) { return cp < 0x20 || cp == 0x7f || capk__unseen(cp); }       /* it draws nothing */

/* the code point alone, in the font f itself */
static int glyph_step(const capk_font *f, int px, unsigned cp)
{
    if (blank(cp)) return 0;
    if (!f) return 6 * 64 * old_scale(px);
    return (int)(((int64_t)capk__font_units(f, capk__font_glyph(f, cp)) * px * 64 + f->upem / 2) / f->upem);
}

/* The character at *s, its bytes ending by e, drawn if c with the pen at x, base; *s moves past
   it. Returns how far it moves the pen, in 1/64 pixel. */
static int step(capk_canvas *c, capk_font *f, int x, int base, int px, uint32_t color,
                const char **s, const char *e)
{
    const unsigned char *u = (const unsigned char *)*s;
    const char *end = *s + 1;                          /* ASCII alone needs no looking around */
    if (u[0] >= 0x80 || (e > end && u[1] >= 0x80)) {
        end = *s + capk_char_next(*s, 0);
        if (end > e) end = e;
        int adv = capk__emoji(c, f, x, base, px, color, *s, (size_t)(end - *s));
        if (adv >= 0) { *s = end; return adv; }
    }
    int pen = 0, old = old_scale(px);
    capk_font *own = f;
    while (*s < end) {                                 /* a letter, and any marks over it */
        unsigned cp = capk_utf8_next(s);
        if (cp >= 0x80) {                              /* one letter in parts, and a font that has it */
            for (unsigned whole; *s < end; cp = whole) {
                const char *next = *s;
                if (!(whole = capk__together(cp, capk_utf8_next(&next)))) break;
                *s = next;
            }
            f = own;
            if (!blank(cp) && !(f && capk__font_glyph(f, cp))) f = far_font(f, cp);
            if (!f) f = own;
        }
        int adv = glyph_step(f, px, cp), at = x + ((pen + 32) >> 6);
        if (c && adv && !f) {
            char one[5] = { 0 };
            capk_utf8_put(one, cp);
            capk__text(c, at, base - 7 * old, old, color, one);
        } else if (c && f && !blank(cp)) {
            const glyph *gl = get_glyph(f, capk__font_glyph(f, cp), px);
            if (gl && gl->mask)
                capk__alpha_draw(c, gl->mask, gl->w, gl->h, at + gl->left, base + gl->top, color);
        }
        pen += adv;
    }
    return pen;
}

int capk_font_step(const capk_font *f, int px, const char **s, const char *end)
{
    if (f) px = clamp_px(px);
    /* nothing is drawn, so nothing of the font changes */
    return *s < end ? step(NULL, (capk_font *)(uintptr_t)f, 0, 0, px, 0, s, end) : 0;
}

int capk_font_advance(const capk_font *f, int px, unsigned cp)
{
    char one[5] = { 0 };
    const char *s = one;
    return cp ? capk_font_step(f, px, &s, one + capk_utf8_put(one, cp)) : 0;
}

/* the bytes from s to e (e NULL: to the end) at x, y; the advance in pixels */
static int run(capk_canvas *c, capk_font *f, int x, int y, int px, uint32_t color,
               const char *s, const char *e)
{
    if (f && !(px = clamp_px(px))) return 0;
    int base = y + capk_font_ascent(f, px);
    int64_t pen = 0;                                   /* in 1/64 pixel */
    if (!e) e = s + strlen(s);
    while (s < e) pen += step(c, f, x + (int)((pen + 32) >> 6), base, px, color, &s, e);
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
    const char *all = s + strcspn(s, "\n");
    for (int64_t pen = 0; end < all; ) {
        pen += capk_font_step(f, px, &end, all);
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
    int fit = from;                                    /* the last place so far where a line may end */
    int64_t pen = 0;
    for (int at = from; at < end; ) {
        const char *p = s + at;
        int space = *p == ' ';
        pen += capk_font_step(f, px, &p, s + end);
        int next = (int)(p - s);
        if (!space && (pen + 32) >> 6 > w) return fit > from ? fit : at > from ? at : next;
        if (space || capk_char_breaks(s, (size_t)next)) fit = next;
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
        const char *e = s;                   /* a word: up to where a line may end */
        do e += capk_char_next(e, 0); while (*e && *e != ' ' && *e != '\n' && !capk_char_breaks(s, (size_t)(e - s)));
        int w = run(NULL, f, 0, 0, px, 0, s, e);
        if (x > b.x && x + w > right) { NEWLINE; continue; }   /* wrap before it */
        if (x + w <= right) {
            x += run(c, f, x, y, px, color, s, e);
            s = e;
            continue;
        }
        while (s < e && FITS_LINE) {         /* a word wider than the box breaks anywhere */
            const char *q = s + capk_char_next(s, 0);
            if (q > e) q = e;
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
