/* runtime/font.c on the host, under ASan and UBSan. The test writes its own small TrueType
 * font, so no font file goes in the repository: squares, a square with a hole, a circle of
 * curves (one with on-curve points, one with none), and composites. Then it checks the
 * coverage the rasterizer fills, the cmap lookups, the metrics and wrapping, and that a
 * truncated or corrupted font is refused or drawn without a bad read. */
#include "capk.h"
#include <android/font_matcher.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL font: "); printf(__VA_ARGS__); \
    printf("  (%s:%d)\n", __FILE__, __LINE__); } } while (0)

int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
    return 0;
}

/* the font matcher, faked: every family is the font the test wrote to font_path */
static char font_path[256];
struct AFont { int unused; };
static struct AFont the_font;
static char the_matcher;
AFontMatcher *AFontMatcher_create(void) { return (AFontMatcher *)(void *)&the_matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t weight, bool italic)
{
    (void)m; (void)weight; (void)italic;
}
uint16_t AFont_getWeight(const AFont *f) { (void)f; return 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text,
                          const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)text; (void)n; (void)run;
    return &the_font;
}
const char *AFont_getFontFilePath(const AFont *f) { (void)f; return font_path; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

/* ------------------------------------------------------------------ writing a font */

typedef struct { uint8_t b[8192]; size_t n; } buf;
static void w8(buf *o, int v) { o->b[o->n++] = (uint8_t)v; }
static void w16(buf *o, int v) { w8(o, v >> 8); w8(o, v); }
static void w32(buf *o, uint32_t v) { w16(o, (int)(v >> 16)); w16(o, (int)(v & 0xffff)); }
static void wbuf(buf *o, const buf *b) { memcpy(o->b + o->n, b->b, b->n); o->n += b->n; }

typedef struct { int x, y, on; } pt;

/* a simple glyph: contours given as point counts. Deltas are written in each of the forms the
   format has (same, short +/-, word) and runs of equal flags with the repeat flag. */
static void simple(buf *o, const pt *p, const int *ends, int nc)
{
    int n = ends[nc - 1] + 1, x0 = p[0].x, x1 = x0, y0 = p[0].y, y1 = y0;
    for (int i = 0; i < n; i++) {
        if (p[i].x < x0) x0 = p[i].x;
        if (p[i].x > x1) x1 = p[i].x;
        if (p[i].y < y0) y0 = p[i].y;
        if (p[i].y > y1) y1 = p[i].y;
    }
    w16(o, nc); w16(o, x0); w16(o, y0); w16(o, x1); w16(o, y1);
    for (int c = 0; c < nc; c++) w16(o, ends[c]);
    w16(o, 0);                                         /* no instructions */
    uint8_t fl[64];
    int px = 0, py = 0;
    for (int i = 0; i < n; i++) {
        int dx = p[i].x - px, dy = p[i].y - py, f = p[i].on ? 1 : 0;
        if (dx == 0) f |= 16;
        else if (dx > -256 && dx < 256) f |= 2 | (dx > 0 ? 16 : 0);
        if (dy == 0) f |= 32;
        else if (dy > -256 && dy < 256) f |= 4 | (dy > 0 ? 32 : 0);
        fl[i] = (uint8_t)f;
        px = p[i].x;
        py = p[i].y;
    }
    for (int i = 0; i < n;) {
        int r = 0;
        while (i + r + 1 < n && fl[i + r + 1] == fl[i] && r < 255) r++;
        if (r) { w8(o, fl[i] | 8); w8(o, r); } else w8(o, fl[i]);
        i += r + 1;
    }
    for (int k = 0; k < 2; k++) {
        int prev = 0;
        for (int i = 0; i < n; i++) {
            int v = k ? p[i].y : p[i].x, d = v - prev, f = fl[i];
            prev = v;
            if (f & (k ? 4 : 2)) w8(o, d < 0 ? -d : d);
            else if (!(f & (k ? 32 : 16))) w16(o, d);
        }
    }
}

static void rect(buf *o, int x0, int y0, int x1, int y1)
{
    pt p[4] = { { x0, y0, 1 }, { x0, y1, 1 }, { x1, y1, 1 }, { x1, y0, 1 } };
    int e[1] = { 3 };
    simple(o, p, e, 1);
}

/* a circle of 8 quadratic arcs around 500,500, radius 400: on-curve points at every 45
   degrees and controls between them, or (all_off) only the controls, whose midpoints are
   the same on-curve points */
static void circle(buf *o, int all_off)
{
    pt p[16];
    int n = 0;
    double r = 400, rc = r / cos(M_PI / 8);
    for (int i = 0; i < 8; i++) {
        double a = -i * M_PI / 4, b = a - M_PI / 8;   /* clockwise */
        if (!all_off) p[n++] = (pt){ (int)lround(500 + r * cos(a)), (int)lround(500 + r * sin(a)), 1 };
        p[n++] = (pt){ (int)lround(500 + rc * cos(b)), (int)lround(500 + rc * sin(b)), 0 };
    }
    int e[1] = { n - 1 };
    simple(o, p, e, 1);
}

/* 'A' to 'H' are glyphs 1 to 8, in order: format 4 maps them with one delta */
enum { G_NOTDEF, G_SQUARE, G_HOLE, G_CIRCLE, G_CIRCLE_OFF, G_TWO, G_HALF, G_XY, G_2X2, G_SPACE,
       NG };
static const int adv[NG] = { 600, 1000, 1100, 1200, 1000, 1500, 600, 1000, 1000, 500 };

static void composite(buf *o, int kind)
{
    w16(o, -1); w16(o, 0); w16(o, 0); w16(o, 1500); w16(o, 1000);
    if (kind == G_TWO) {          /* the square at half size, twice: at 0 and at 1000 units */
        w16(o, 1 | 2 | 8 | 0x20); w16(o, G_SQUARE); w16(o, 0); w16(o, 0); w16(o, 0x2000);
        w16(o, 1 | 2 | 8); w16(o, G_SQUARE); w16(o, 1000); w16(o, 0); w16(o, 0x2000);
    } else if (kind == G_XY) {    /* x scale 1, y scale 1/2, byte offsets */
        w16(o, 2 | 0x40); w16(o, G_SQUARE); w8(o, 0); w8(o, 0); w16(o, 0x4000); w16(o, 0x2000);
    } else {                      /* 2x2: x halved */
        w16(o, 2 | 0x80); w16(o, G_SQUARE); w8(o, 0); w8(o, 0);
        w16(o, 0x2000); w16(o, 0); w16(o, 0); w16(o, 0x4000);
    }
}

/* the cmap: 'A'.. to the glyphs in order, 'a'-'c' through idRangeOffset's glyph array,
   and in format 12 also U+1F600 */
static const struct { unsigned cp; int g; } map[] = {
    { ' ', G_SPACE }, { 'A', G_SQUARE }, { 'B', G_HOLE }, { 'C', G_CIRCLE },
    { 'D', G_CIRCLE_OFF }, { 'E', G_TWO }, { 'F', G_HALF }, { 'G', G_XY }, { 'H', G_2X2 },
    { 'a', G_SQUARE }, { 'b', G_HOLE }, { 'c', G_CIRCLE }, { 0x1f600, G_CIRCLE },
};
#define NMAP (int)(sizeof map / sizeof *map)

static void cmap4(buf *o)
{
    /* segments: ' ', 'A'-'H' (delta), 'a'-'c' (glyph array), 0xffff */
    int seg = 4;
    w16(o, 4); w16(o, 0); w16(o, 0);              /* format, length (unchecked), language */
    w16(o, seg * 2); w16(o, 4); w16(o, 1); w16(o, 0);
    w16(o, ' '); w16(o, 'H'); w16(o, 'c'); w16(o, 0xffff);           /* ends */
    w16(o, 0);                                                       /* pad */
    w16(o, ' '); w16(o, 'A'); w16(o, 'a'); w16(o, 0xffff);           /* starts */
    w16(o, (G_SPACE - ' ') & 0xffff); w16(o, (G_SQUARE - 'A') & 0xffff); w16(o, 0); w16(o, 1);
    /* idRangeOffset: from its own slot to the glyph array after the table, for 'a' */
    w16(o, 0); w16(o, 0); w16(o, 2 * 2); w16(o, 0);
    w16(o, G_SQUARE); w16(o, G_HOLE); w16(o, G_CIRCLE);
}

static void cmap12(buf *o)
{
    w16(o, 12); w16(o, 0); w32(o, 0); w32(o, 0);
    w32(o, NMAP);
    for (int i = 0; i < NMAP; i++) { w32(o, map[i].cp); w32(o, map[i].cp); w32(o, (uint32_t)map[i].g); }
}

/* the whole font into out; with12: a format 12 subtable as well as format 4 */
static size_t make_font(uint8_t *out, int with12, int long_loca)
{
    buf glyf = { .n = 0 }, loca = { .n = 0 };
    size_t at[NG + 1];
    for (int g = 0; g < NG; g++) {
        at[g] = glyf.n;
        if (g == G_NOTDEF) rect(&glyf, 0, 0, 500, 500);
        else if (g == G_SQUARE) rect(&glyf, 0, 0, 1000, 1000);
        else if (g == G_HOLE) {
            pt p[8] = { { 0, 0, 1 }, { 0, 1000, 1 }, { 1000, 1000, 1 }, { 1000, 0, 1 },
                        { 250, 250, 1 }, { 750, 250, 1 }, { 750, 750, 1 }, { 250, 750, 1 } };
            int e[2] = { 3, 7 };
            simple(&glyf, p, e, 2);
        } else if (g == G_CIRCLE || g == G_CIRCLE_OFF) circle(&glyf, g == G_CIRCLE_OFF);
        else if (g == G_HALF) rect(&glyf, 50, 0, 550, 500);
        else if (g == G_TWO || g == G_XY || g == G_2X2) composite(&glyf, g);
        if (glyf.n & 1) w8(&glyf, 0);                  /* short loca needs even offsets */
    }
    at[NG] = glyf.n;
    for (int g = 0; g <= NG; g++) {
        if (long_loca) w32(&loca, (uint32_t)at[g]);
        else w16(&loca, (int)(at[g] / 2));
    }
    buf head = { .n = 0 }, hhea = { .n = 0 }, maxp = { .n = 0 }, hmtx = { .n = 0 }, cmap = { .n = 0 };
    w32(&head, 0x10000); w32(&head, 0); w32(&head, 0); w32(&head, 0x5f0f3cf5);
    w16(&head, 0); w16(&head, 1000);                 /* flags, unitsPerEm */
    while (head.n < 50) w8(&head, 0);
    w16(&head, long_loca); w16(&head, 0);
    w32(&hhea, 0x10000); w16(&hhea, 800); w16(&hhea, -200); w16(&hhea, 0);
    while (hhea.n < 34) w8(&hhea, 0);
    w16(&hhea, NG);
    w32(&maxp, 0x5000); w16(&maxp, NG);
    for (int g = 0; g < NG; g++) { w16(&hmtx, adv[g]); w16(&hmtx, 0); }
    buf c4 = { .n = 0 }, c12 = { .n = 0 };
    cmap4(&c4);
    cmap12(&c12);
    w16(&cmap, 0); w16(&cmap, with12 ? 2 : 1);
    w16(&cmap, 3); w16(&cmap, 1); w32(&cmap, with12 ? 20 : 12);
    if (with12) { w16(&cmap, 3); w16(&cmap, 10); w32(&cmap, (uint32_t)(20 + c4.n)); }
    wbuf(&cmap, &c4);
    if (with12) wbuf(&cmap, &c12);

    const char *tags[] = { "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp" };
    const buf *tabs[] = { &cmap, &glyf, &head, &hhea, &hmtx, &loca, &maxp };
    int nt = 7;
    buf o = { .n = 0 };
    w32(&o, 0x10000); w16(&o, nt); w16(&o, 0); w16(&o, 0); w16(&o, 0);
    size_t off = 12 + 16 * (size_t)nt;
    for (int i = 0; i < nt; i++) {
        memcpy(o.b + o.n, tags[i], 4); o.n += 4;
        w32(&o, 0); w32(&o, (uint32_t)off); w32(&o, (uint32_t)tabs[i]->n);
        off += (tabs[i]->n + 3) & ~(size_t)3;
    }
    for (int i = 0; i < nt; i++) {
        wbuf(&o, tabs[i]);
        while (o.n & 3) w8(&o, 0);
    }
    memcpy(out, o.b, o.n);
    return o.n;
}

/* ------------------------------------------------------------------ checks */

#define W 64
static uint32_t px[W * W];
static capk_canvas canvas = { px, W, W, W };
#define BLACK 0xff000000u

static void clear(void) { for (int i = 0; i < W * W; i++) px[i] = BLACK; }
static int at(int x, int y) { return (int)(px[y * W + x] & 0xff); }  /* red, 0..255 */
static double inked(void)                    /* the area drawn, in pixels */
{
    double s = 0;
    for (int i = 0; i < W * W; i++) s += (px[i] & 0xff) / 255.0;
    return s;
}

static void draw(capk_font *f, int x, int y, int size, const char *s)
{
    clear();
    capk_font_text(&canvas, f, x, y, size, 0xffffffffu, s);
}

/* text cut to a width: it fits, and is as long as it can be */
static void cuts(capk_font *f, const char *how)
{
    static uint32_t whole[W * W];
    int all = capk_font_width(f, 10, "ABAB"), dots = capk_font_width(f, 10, "...");
    for (int w = 0; w <= all; w++) {
        int got = capk_font_cut(NULL, f, 0, 0, w, 10, 0, "ABAB\nA"), most = dots;
        for (int n = 1; n < 4 && w < all; n++) {
            char s[8];
            snprintf(s, sizeof s, "%.*s...", n, "ABAB");
            if (capk_font_width(f, 10, s) <= w) most = capk_font_width(f, 10, s);
        }
        CHECK(got == (w == all ? all : most), "%s: cut to %d, text is %d wide", how, w, got);
    }
    clear();
    capk_font_text(&canvas, f, 0, 0, 10, 0xffffffffu, "A...");
    memcpy(whole, px, sizeof whole);
    clear();
    capk_font_cut(&canvas, f, 0, 0, capk_font_width(f, 10, "A..."), 10, 0xffffffffu, "AAAAAA");
    CHECK(!memcmp(px, whole, sizeof whole), "%s: text that is cut is not drawn as \"A...\"", how);
}

static void checks(capk_font *f, const char *how)
{
    CHECK(capk_font_ascent(f, 100) == 80 && capk_font_line(f, 100) == 100,
          "%s: ascent %d, line %d at 100 px", how, capk_font_ascent(f, 100), capk_font_line(f, 100));
    CHECK(capk_font_width(f, 100, "AB") == 210, "%s: AB is %d wide", how, capk_font_width(f, 100, "AB"));
    CHECK(capk_font_width(f, 100, "abc") == 330, "%s: abc (glyph array) is %d wide", how,
          capk_font_width(f, 100, "abc"));
    CHECK(capk_font_width(f, 100, "Z") == 60, "%s: Z, unmapped, is %d wide (.notdef 60)", how,
          capk_font_width(f, 100, "Z"));
    CHECK(capk_font_width(f, 100, "A\nA") == 200, "%s: a newline has width", how);

    /* the square: 10x10 px, its top at the baseline 8 px down less 10 */
    draw(f, 2, 5, 10, "A");
    CHECK(at(2, 3) == 255 && at(11, 12) == 255 && at(1, 3) == 0 && at(12, 3) == 0 &&
          at(2, 2) == 0 && at(2, 13) == 0, "%s: the square's edges", how);
    CHECK(fabs(inked() - 100) < 0.5, "%s: the square inks %.2f px, not 100", how, inked());
    /* half pixels: x from 0.5 to 5.5 */
    draw(f, 0, 10, 10, "F");
    CHECK(abs(at(0, 15) - 128) <= 2 && abs(at(5, 15) - 128) <= 2 && at(1, 15) == 255,
          "%s: half-pixel edges %d %d", how, at(0, 15), at(5, 15));
    CHECK(fabs(inked() - 25) < 0.5, "%s: the half square inks %.2f", how, inked());
    /* the hole */
    draw(f, 0, 10, 40, "B");                           /* rows 2 to 41, the hole 12 to 31 */
    CHECK(at(20, 22) == 0 && at(5, 22) == 255, "%s: the hole is not empty", how);
    CHECK(fabs(inked() - 1200) < 1, "%s: the ring inks %.2f px, not 1200", how, inked());
    /* the circle, radius 20 px: area 400 pi */
    double want = 400 * M_PI;
    draw(f, 0, 10, 50, "C");
    double c1 = inked();
    CHECK(fabs(c1 - want) < want / 100, "%s: the circle inks %.1f px, not %.1f", how, c1, want);
    draw(f, 0, 10, 50, "D");
    CHECK(fabs(inked() - c1) < want / 200, "%s: all off-curve, the circle inks %.1f, not %.1f",
          how, inked(), c1);
    /* composites */
    draw(f, 0, 0, 20, "E");
    CHECK(fabs(inked() - 200) < 1 && at(5, 10) == 255 && at(25, 10) == 255 && at(15, 10) == 0,
          "%s: two half squares ink %.2f", how, inked());
    draw(f, 0, 5, 10, "G");
    CHECK(fabs(inked() - 50) < 0.5, "%s: the x/y scaled square inks %.2f, not 50", how, inked());
    draw(f, 0, 5, 10, "H");
    CHECK(fabs(inked() - 50) < 0.5, "%s: the 2x2 scaled square inks %.2f, not 50", how, inked());
    /* .notdef for what the font lacks */
    draw(f, 0, 0, 10, "Z");
    CHECK(fabs(inked() - 25) < 0.5, "%s: .notdef inks %.2f, not 25", how, inked());
    /* a translucent color, premultiplied: half white over black */
    clear();
    capk_font_text(&canvas, f, 0, 0, 10, 0x80808080u, "A");
    CHECK(px[5 * W + 5] == 0xff808080u, "%s: half white over black is %08x", how, px[5 * W + 5]);
    /* clipped at every edge: ASan would catch a write past the canvas */
    clear();
    capk_font_text(&canvas, f, -15, -15, 40, 0xffffffffu, "AB");
    capk_font_text(&canvas, f, W - 10, W - 10, 40, 0xffffffffu, "AB");
    capk_font_text(&canvas, f, 0, 0, 100000, 0xffffffffu, "C");      /* clamped size */
    /* wrapping: "A A A" at 10 px is 10 + 5 + 10 + 5 + 10 */
    int cx, cy;
    capk_box b = { 0, 0, 25, 40 };
    const char *end = capk_font_wrap(&canvas, f, b, 10, 0xffffffffu, "A A A", &cx, &cy);
    CHECK(!*end && cy == 10 && cx == 10, "%s: wrap ends at %d,%d", how, cx, cy);
    b.h = 10;
    end = capk_font_wrap(NULL, f, b, 10, 0, "A A A", NULL, NULL);
    CHECK(strcmp(end, "A") == 0, "%s: one line holds \"%s\" back, not \"A\"", how, end);
    b.w = 15;
    b.h = 40;
    end = capk_font_wrap(NULL, f, b, 10, 0, "AAAA", &cx, &cy);
    CHECK(!*end && cy == 30 && cx == 10, "%s: a long word breaks, ending at %d,%d", how, cx, cy);
    cuts(f, how);
}

int main(void)
{
    static uint8_t ttf[8192], bad[8192];
    size_t n = make_font(ttf, 1, 0);
    capk_font *f = capk_font_open(ttf, n);
    CHECK(f != NULL, "the font does not open");
    if (f) {
        checks(f, "format 12, short loca");
        CHECK(capk_font_width(f, 100, "\xf0\x9f\x98\x80") == 120, "U+1F600 is %d wide",
              capk_font_width(f, 100, "\xf0\x9f\x98\x80"));
        for (int i = 0; i < 1000; i++) {               /* past the cache's size: it empties */
            clear();
            capk_font_text(&canvas, f, 0, 0, 5 + i % 300, 0xffffffffu, "ABCD");
        }
        draw(f, 2, 5, 10, "A");
        CHECK(fabs(inked() - 100) < 0.5, "the square, after the cache emptied, inks %.2f", inked());
        capk_font_free(f);
    }
    n = make_font(ttf, 0, 1);
    f = capk_font_open(ttf, n);
    CHECK(f != NULL, "the font with only format 4 does not open");
    if (f) {
        checks(f, "format 4, long loca");
        CHECK(capk_font_width(f, 100, "\xf0\x9f\x98\x80") == 60, "U+1F600 is not .notdef in format 4");
        capk_font_free(f);
    }

    /* from a file, and as the system's font */
    snprintf(font_path, sizeof font_path, "/tmp/capk-font-test-%d.ttf", (int)getpid());
    FILE *fp = fopen(font_path, "wb");
    if (fp) { fwrite(ttf, 1, n, fp); fclose(fp); }
    f = capk_font_file(font_path, 0);
    CHECK(f && capk_font_width(f, 100, "AB") == 210, "the font from a file");
    capk_font_free(f);
    CHECK(!capk_font_file(font_path, 1), "index 1 of a font that is not a collection opens");
    f = capk_font_system("sans-serif");
    CHECK(f && capk_font_width(f, 100, "AB") == 210, "the system font");
    capk_font_free(f);
    unlink(font_path);
    CHECK(!capk_font_file(font_path, 0), "a missing file opens");

    /* refusing what is not a font, and reading only inside what is given */
    CHECK(!capk_font_open(NULL, 0) && !capk_font_open("OTTO....", 8), "not fonts open");
    CHECK(capk_font_width(NULL, 18, "AB\n") == 24 && capk_font_line(NULL, 18) == 20, "without a font, AB is %d wide, a line %d high",
          capk_font_width(NULL, 18, "AB\n"), capk_font_line(NULL, 18));
    static uint32_t other[W * W];
    capk_canvas o = { other, W, W, W };
    clear();
    for (int i = 0; i < W * W; i++) other[i] = px[0];
    capk_font_text(&canvas, NULL, 3, 4, 18, 0xffffffffu, "A\xc3\xa9");
    capk_text(&o, 3, 6, 2, 0xffffffffu, "A\xc3\xa9");
    CHECK(!memcmp(px, other, sizeof other), "without a font, text is not drawn in the 5x7 one");
    cuts(NULL, "no font");
    int opened = 0;
    for (size_t len = 0; len < n; len++) {             /* cut short anywhere */
        uint8_t *cut = malloc(len ? len : 1);
        memcpy(cut, ttf, len);
        capk_font *g = capk_font_open(cut, len);
        if (g) { opened++; draw(g, 0, 0, 30, "ABCDEFGHZ abc"); capk_font_free(g); }
        free(cut);
    }
    uint32_t seed = 1;
    for (int i = 0; i < 20000; i++) {                  /* bytes changed at random */
        memcpy(bad, ttf, n);
        for (int k = 0; k < 1 + i % 4; k++) {
            seed = seed * 1103515245 + 12345;
            bad[(seed >> 8) % n] = (uint8_t)(seed >> 20);
        }
        capk_font *g = capk_font_open(bad, n);
        if (g) { draw(g, 0, 0, 1 + i % 60, "ABCDEFGHZ abc"); capk_font_free(g); }
    }
    printf("%s font: TrueType outlines, cmap 4 and 12, composites, metrics, wrapping;"
           " %d of %zu cut-short fonts opened\n", fails ? "FAIL" : "ok  ", opened, n);
    return fails != 0;
}
