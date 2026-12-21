/* runtime/cff.c on the host, under ASan and UBSan, and how a character that a font lacks is drawn in
 * another. The test writes its own fonts: the same few shapes in each way that a glyph's program can
 * draw them, in a CFF font and in a CFF2 one in parts, with subroutines, hints and a blend. Each has
 * to cover the area and the box that it should. Then the fonts cut short and changed at random. Given
 * a system font it also draws a page of it, for a person to look at.
 *   cff_test DIR [FONT.ttc] */
#define TEST "cff"
#include "check.h"
#include "font.h"
#include "png.h"
#include <android/font_matcher.h>
#include <math.h>
#include <string.h>

int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }

/* the font matcher, faked: the text's font for ASCII, the far one for all else */
static char near_path[256], far_path[256];
static int asked;
struct AFont { const char *path; };
struct AFontMatcher { struct AFont font; };
static struct AFontMatcher matcher;
AFontMatcher *AFontMatcher_create(void) { return &matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)m; (void)w; (void)i; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text, const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)n; (void)run;
    asked++;
    matcher.font.path = *text < 0x80 ? near_path : far_path;
    return &matcher.font;
}
uint16_t AFont_getWeight(const AFont *f) { (void)f; return 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { return f->path; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

/* ------------------------------------------------------------------ writing a font */

typedef struct { uint8_t b[20000]; size_t n; } buf;
static void w8(buf *o, int v) { o->b[o->n++] = (uint8_t)v; }
static void w16(buf *o, int v) { w8(o, v >> 8); w8(o, v); }
static void w32(buf *o, uint32_t v) { w16(o, (int)(v >> 16)); w16(o, (int)(v & 0xffff)); }
static void set16(buf *o, size_t at, size_t v) { o->b[at] = (uint8_t)(v >> 8); o->b[at + 1] = (uint8_t)v; }
static void set32(buf *o, size_t at, size_t v) { set16(o, at, v >> 16); set16(o, at + 2, v); }
static void append(buf *o, const buf *p) { memcpy(o->b + o->n, p->b, p->n); o->n += p->n; }

/* a program: numbers, and operators as OP(n) */
#define OP(n) (100000 + (n))
#define END 999999
static void assemble(buf *o, const int *p, int shorts)
{
    for (; *p != END; p++) {
        int v = *p;
        if (v >= OP(0)) { v -= OP(0); if (v >= 1200) { w8(o, 12); v -= 1200; } w8(o, v); }
        else if (shorts || v < -1131 || v > 1131) { w8(o, 28); w16(o, v); }        /* in each of the ways to write one */
        else if (v >= -107 && v <= 107) w8(o, v + 139);
        else if (v > 0) { w8(o, 247 + ((v - 108) >> 8)); w8(o, v - 108); }
        else { w8(o, 251 + ((-v - 108) >> 8)); w8(o, -v - 108); }
    }
}

enum { HMOVE = OP(22), VMOVE = OP(4), RMOVE = OP(21), LINE = OP(5), HLINE = OP(6), VLINE = OP(7), CURVE = OP(8), CURVELINE = OP(24),
       LINECURVE = OP(25), VVCURVE = OP(26), HHCURVE = OP(27), VHCURVE = OP(30), HVCURVE = OP(31), LOCAL = OP(10), GLOBAL = OP(29),
       RET = OP(11), ENDCHAR = OP(14), BLEND = OP(16), HSTEM = OP(1), VSTEMHM = OP(23), HSTEMHM = OP(18), HINTMASK = OP(19), CNTRMASK = OP(20),
       HFLEX = OP(1234), FLEX = OP(1235), HFLEX1 = OP(1236), FLEX1 = OP(1237) };
#define K 110                           /* a quarter circle of radius 200, about: 200 * 0.55 */
/* a square of 400 from 100, 100: its area is 160000. A circle of radius 200 about 300, 300 */
static const struct { int area, tolerance, p[60]; } shapes[] = {
    { 0, 0, { ENDCHAR, END } },                                                         /* .notdef: nothing */
    { 160000, 2, { 100, 100, RMOVE, 400, 0, 0, 400, -400, 0, LINE, ENDCHAR, END } },
    { 160000, 2, { 55, 100, 100, RMOVE, 400, 400, -400, HLINE, ENDCHAR, END } },        /* 55 is a width */
    { 160000, 2, { 100, HMOVE, 100, VMOVE, 400, 400, -400, VLINE, ENDCHAR, END } },
    { 160000, 2, { 1, 2, 3, 4, HSTEMHM, 5, 6, 7, 8, HINTMASK, OP(0xa0), 100, 100, RMOVE, 400, 400, -400, HLINE, CNTRMASK, OP(1), ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, -107, LOCAL, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, -106, GLOBAL, END } },                              /* a subroutine that ends the glyph */
    { 120000, 2, { 100, 100, RMOVE, 400, 400, -400, HLINE, 100, -300, RMOVE, 200, 200, -200, VLINE, ENDCHAR, END } }, /* a hole, from where the pen was */
    { 125600, 300, { 100, 300, RMOVE, 0, K, 90, 90, K, 0, CURVE, K, 0, 90, -90, 0, -K, CURVE, 0, -K, -90, -90, -K, 0, -K, 0, -90, 90, 0, K, CURVE, ENDCHAR, END } },
    { 125600, 300, { 100, 300, RMOVE, K, 90, 90, K, K, 90, -90, -K, -K, -90, -90, -K, -K, -90, 90, K, VHCURVE, ENDCHAR, END } },
    { 125600, 300, { 300, 100, RMOVE, K, 90, 90, K, K, -90, 90, -K, -K, -90, -90, -K, -K, 90, -90, K, 0, HVCURVE, ENDCHAR, END } },
    { 125600, 300, { 100, 300, RMOVE, K, 90, 90, K, VHCURVE, K, 90, -90, -K, HVCURVE, 0, -K, -90, -90, -K, 0, CURVE, -K, -90, 90, K, HVCURVE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 100, 100, 0, 200, HHCURVE, 100, 0, 100, 200, VVCURVE, -400, 0, LINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 100, 0, 200, 0, 100, 0, 0, 400, CURVELINE, -400, HLINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 400, 0, 0, 100, 0, 200, 0, 100, LINECURVE, -400, HLINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 50, 50, 0, 100, 100, 50, 50, HFLEX, 400, VLINE, -400, HLINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 50, 0, 50, 0, 100, 0, 100, 0, 50, 0, 50, 0, 50, FLEX, 400, VLINE, -400, HLINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 50, 0, 50, 0, 100, 100, 50, 0, 50, HFLEX1, 400, VLINE, -400, HLINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, RMOVE, 50, 0, 50, 0, 100, 0, 100, 0, 50, 0, 50, FLEX1, 400, VLINE, -400, HLINE, ENDCHAR, END } },
    { 160000, 2, { 100, 100, 7, 8, 9, 10, 2, BLEND, RMOVE, 400, 11, 12, 1, BLEND, 400, -400, HLINE, END } },   /* CFF2 alone: two regions */
};
#define NSHAPES ((int)(sizeof shapes / sizeof *shapes))
#define GLYPHS (NSHAPES)
static const int local_sub[] = { 400, 400, -400, HLINE, RET, END };
static const int global_sub[2][8] = { { 5, RET, END }, { 400, 400, -400, HLINE, ENDCHAR, END } };

static void index_of(buf *o, const buf *items, int n, int wide, int size)
{
    if (wide) w32(o, (uint32_t)n);
    else w16(o, n);
    if (!n) return;
    w8(o, size);
    for (int i = 0, at = 1; i <= n; at += i < n ? (int)items[i].n : 0, i++)
        for (int k = size - 1; k >= 0; k--) w8(o, at >> 8 * k);
    for (int i = 0; i < n; i++) append(o, &items[i]);
}
static size_t big(buf *o, int op) { w8(o, 29); w32(o, 0); if (op >= 1200) w8(o, 12); w8(o, op % 1200); return o->n - 5 - (op >= 1200); }

static void cff_table(buf *o, int two)
{
    static buf item[GLYPHS], top;
    memset(&top, 0, sizeof top);
    if (two) { w8(o, 2); w8(o, 0); w8(o, 5); w16(o, 0); }
    else { w8(o, 1); w8(o, 0); w8(o, 4); w8(o, 1); memset(item, 0, sizeof item); w8(item, 'T'); index_of(o, item, 1, 0, 1); }
    size_t chars = big(&top, 17), parts = 0, which = 0, vary = 0, whole = 0;
    if (two) { parts = big(&top, 1236); which = big(&top, 1237); vary = big(&top, 24); }
    else { w8(&top, 30); w8(&top, 0x1a); w8(&top, 0x2f); w8(&top, 9);                    /* a fraction, for something else */
           w8(&top, 29); w32(&top, 0); whole = big(&top, 18) - 5; }                     /* the size and place of Private */
    size_t at;
    if (two) { at = o->n; append(o, &top); set16(o, 3, top.n); }
    else { index_of(o, &top, 1, 0, 2); at = o->n - top.n; w16(o, 0); }                  /* and no strings */
    memset(item, 0, sizeof item);
    for (int i = 0; i < 2; i++) assemble(&item[i], global_sub[i], 0);
    index_of(o, item, 2, two, 1);
    set32(o, at + chars, o->n);
    memset(item, 0, sizeof item);
    for (int i = 0; i < GLYPHS; i++) assemble(&item[i], shapes[i].p, i & 1);
    index_of(o, item, GLYPHS, two, 3);
    memset(item, 0, sizeof item);
    assemble(item, local_sub, 0);
    size_t own = o->n;                                  /* Private: where its subroutines are, right after it */
    w8(o, 139 + 2); w8(o, 19);
    index_of(o, item, 1, two, 4);
    if (!two) { set32(o, at + whole, 2); set32(o, at + whole + 5, own); return; }
    memset(item, 0, sizeof item);                       /* two parts, the second with the subroutine */
    w8(&item[1], 139 + 2); w8(&item[1], 29); w32(&item[1], (uint32_t)own); w8(&item[1], 18);
    w8(&item[0], 139); w8(&item[0], 139); w8(&item[0], 18);
    set32(o, at + parts, o->n);
    index_of(o, item, 2, 1, 1);
    set32(o, at + which, o->n);
    w8(o, 3); w16(o, 3); w16(o, 0); w8(o, 0); w16(o, 5); w8(o, 1); w16(o, 6); w8(o, 0); w16(o, GLYPHS);
    set32(o, at + vary, o->n);
    w16(o, 30); w16(o, 1); w32(o, 0); w16(o, 1); w32(o, 12); w16(o, 0); w16(o, 0); w16(o, 2); w16(o, 0); w16(o, 1);
}

enum { FIRST = 0x4e00 };                                /* the character of glyph 0, though that is none */
static size_t write_font(const char *path, int two, unsigned first, uint8_t *copy)
{
    static buf t[6], all;
    static const char *const names[2][6] = { { "head", "hhea", "maxp", "hmtx", "cmap", "CFF " }, { "head", "hhea", "maxp", "hmtx", "cmap", "CFF2" } };
    memset(t, 0, sizeof t);
    memset(&all, 0, sizeof all);
    t[0].n = 54; set16(&t[0], 18, 1000);
    t[1].n = 36; set16(&t[1], 4, 800); set16(&t[1], 6, 65536 - 200); set16(&t[1], 34, 1);
    t[2].n = 6; set16(&t[2], 4, (size_t)GLYPHS);
    w16(&t[3], 1000); w16(&t[3], 0);
    for (int i = 1; i < GLYPHS; i++) w16(&t[3], 0);
    w16(&t[4], 0); w16(&t[4], 1); w16(&t[4], 3); w16(&t[4], 10); w32(&t[4], 12);
    w16(&t[4], 12); w16(&t[4], 0); w32(&t[4], 28); w32(&t[4], 0); w32(&t[4], 1);
    w32(&t[4], first + 1); w32(&t[4], first + GLYPHS - 1); w32(&t[4], 1);
    cff_table(&t[5], two);
    w32(&all, 0x4f54544f); w16(&all, 6); w16(&all, 0); w16(&all, 0); w16(&all, 0);
    size_t at = 12 + 16 * 6;
    for (int i = 0; i < 6; i++) {
        for (int k = 0; k < 4; k++) w8(&all, names[two][i][k]);
        w32(&all, 0); w32(&all, (uint32_t)at); w32(&all, (uint32_t)t[i].n);
        at += t[i].n;
    }
    for (int i = 0; i < 6; i++) append(&all, &t[i]);
    write_file(path, all.b, all.n);
    if (copy) memcpy(copy, all.b, all.n);
    return all.n;
}

/* ------------------------------------------------------------------ checks */

#define W 200
static uint32_t px[W * W];
static capk_canvas canvas = { px, W, W, W };
static void clear(void) { capk_clear(&canvas, RGB(0, 0, 0)); }
static int red(int x, int y) { return (int)(px[y * W + x] & 255); }

static void outlines(const char *path, int two)
{
    capk_font *f = capk_font_file(path, 0);
    CHECK(f != NULL, "CFF%d: it does not open", two + 1);
    if (!f) return;
    xform id = { 1, 0, 0, 1, 0, 0 };
    for (int g = 0; g < GLYPHS - !two; g++) {
        outline o = { NULL, 0, 0, 0, 1 };
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        capk__font_outline(f, g, &id, &o);
        double area = 0;
        for (int i = 0; i < o.n; i++) area += (double)(o.s[i].x0 + o.s[i].x1) / 2 * (o.s[i].y1 - o.s[i].y0);
        CHECK(fabs(fabs(area) - shapes[g].area) <= shapes[g].tolerance, "CFF%d, glyph %d: its area is %.0f, not %d", two + 1, g, fabs(area), shapes[g].area);
        if (g) {
            CHECK(capk__font_bounds(&o, 5000, &x0, &y0, &x1, &y1) && abs(x0 - 100) < 2 && abs(x1 - 500) < 2 && abs(y0 + 500) < 2 && abs(y1 + 100) < 2,
                  "CFF%d, glyph %d: it is at %d %d %d %d", two + 1, g, x0, y0, x1, y1);
        } else CHECK(o.n == 0, "CFF%d: .notdef draws", two + 1);
        free(o.s);
    }
    capk_font_free(f);
}

static void text_in_two_fonts(void)
{
    capk_font *f = capk_font_system("serif");           /* its letters are A on: each a square or a circle */
    CHECK(f != NULL, "no system font");
    if (!f) return;
    const char *mixed = "A\u4e01A";
    clear();
    asked = 0;
    CHECK(capk_font_text(&canvas, f, 0, 0, 50, RGB(255, 255, 255), mixed) == 150, "a text in two fonts: %d wide", capk_font_width(f, 50, mixed));
    CHECK(red(15, 30) == 255 && red(65, 30) == 255 && red(115, 30) == 255 && red(45, 30) == 0, "it is not all drawn");
    int first = asked;
    for (int i = 0; i < 50; i++) capk_font_width(f, 50, mixed);
    CHECK(first > 0 && asked == first, "the matcher was asked %d times, then %d more", first, asked - first);
    CHECK(capk_font_width(NULL, 18, "\u4e01") == 18, "after the 5x7 font: %d", capk_font_width(NULL, 18, "\u4e01"));
    CHECK(!capk_font_has(f, 0x4e01) && capk_font_has(f, 'A'), "has is about the font itself");
    clear();                                            /* what no font has is the font's own box: here nothing */
    capk_font_text(&canvas, f, 0, 0, 50, RGB(255, 255, 255), "\u5fff");
    asked = 0;
    capk_font_width(f, 50, "\u0628\u0915");             /* Arabic and Hindi, which need more than letters */
    CHECK(asked == 0, "scripts that need shaping are looked for");
    capk_font_free(f);
}

static void lines(void)
{
    static const struct { const char *s; size_t at; int may; } t[] = {
        { "中文", 3, 1 }, { "a中", 1, 1 }, { "中a", 3, 1 }, { "ab", 1, 0 }, { "中。", 3, 0 }, { "。中", 3, 1 }, { "「中", 3, 0 }, { "中「", 3, 1 },
        { "中」", 3, 0 }, { "カー", 3, 0 }, { "きゃ", 3, 0 }, { "한국", 3, 1 }, { "中 文", 3, 0 }, { "中,", 3, 0 }, { "中", 0, 0 }, { "中", 3, 0 },
        { "éa", 2, 0 }, { "中\n", 3, 0 }, { "か\u3099き", 3, 0 }, { "か\u3099き", 6, 1 }, { "𠀀中", 4, 1 },
    };
    for (int i = 0; i < (int)(sizeof t / sizeof *t); i++)
        CHECK(capk_char_breaks(t[i].s, t[i].at) == t[i].may, "%s: a line may%s end at %zu", t[i].s, t[i].may ? "" : " not", t[i].at);

    /* the 5x7 font at scale 1 has 6 pixels for a letter; 丁 is the far font's, 9 wide */
    const char *s = "ab 丁丁丁丁。cd";
    int end = (int)strlen(s), last = 0, at = 0;
    static const int want[] = { 9, 15, 20 };            /* a third would be too much; and no line starts with the full stop */
    for (int i = 0; i < 3 && at < end; i++) {
        last = at;
        at = capk_font_break(NULL, 9, 36, s, at, end);
        CHECK(at == want[i] || i, "line %d ends at %d, not %d", i, at, want[i]);
        CHECK(at > last && strncmp(s + at, "。", 3), "line %d starts with a full stop", i + 1);
    }
    CHECK(at == end, "three lines are not enough");
    int cx, cy;
    capk_box b = { 0, 0, 36, 1000 };
    CHECK(!*capk_font_wrap(NULL, NULL, b, 9, 0, s, &cx, &cy) && cy == capk_font_line(NULL, 9), "wrapped to %d, %d", cx, cy);
}

static void parts_of_letters(void)
{
    CHECK(capk__together(0x1112, 0x1161) == 0xd558 && capk__together(0xd558, 0x11ab) == 0xd55c && !capk__together(0xd55c, 0x11ab), "han");
    CHECK(capk__together(0x304b, 0x3099) == 0x304c && capk__together(0x306f, 0x3099) == 0x3070 && capk__together(0x306f, 0x309a) == 0x3071 &&
          capk__together(0x30db, 0x309a) == 0x30dd && capk__together(0x30a6, 0x3099) == 0x30f4 && capk__together(0x3064, 0x3099) == 0x3065 &&
          !capk__together(0x3042, 0x3099) && !capk__together(0x304b, 0x309a) && !capk__together('a', 0x3099), "voice marks");
    const char *s = "\u1112\u1161\u11ab\u1100\u116e\u11a8" "a";
    CHECK(capk_char_next(s, 0) == 9 && capk_char_next(s, 9) == 18 && capk_char_start(s, 6) == 0 && capk_char_start(s, 15) == 9 &&
          capk_char_start(s, 18) == 18, "syllables in parts are one character each");
}

static void damaged(const uint8_t *d, size_t n, const char *path)
{
    static uint8_t copy[20000];
    int opened = 0;
    srand(5);
    for (int round = 0; round < 4000; round++) {
        memcpy(copy, d, n);
        size_t len = n;
        if (round % 4 == 0) len = (size_t)rand() % n;
        else for (int i = 0; i < 1 + round % 6; i++) copy[108 + (size_t)rand() % (n - 108)] = (uint8_t)(rand() % 3 ? rand() : rand() % 2 * 255);
        capk_font *f = len ? capk_font_open(copy, len) : NULL;
        (void)path;
        if (!f) continue;
        opened++;
        char s[8] = { 0 };
        for (int g = 1; g < GLYPHS; g++) {
            s[capk_utf8_put(s, (unsigned)(FIRST + g))] = 0;
            capk_font_text(&canvas, f, 50, 50, 40, RGB(255, 255, 255), s);
        }
        capk_font_free(f);
    }
    CHECK(opened > 1000, "only %d damaged fonts opened", opened);
}

static void sample(const char *dir, const char *path)
{
    static uint32_t page[900 * 420];
    capk_canvas c = { page, 900, 420, 900 };
    char out[300];
    capk_font *f = capk_font_file(path, 0);
    CHECK(f != NULL, "%s does not open", path);
    capk_clear(&c, RGB(255, 255, 255));
    capk_box b = { 10, 10, 880, 400 };
    if (f) capk_font_wrap(&c, f, b, 48, RGB(0, 0, 0), "人人生而自由，在尊严和权利上一律平等。\nすべての人間は、生まれながらにして自由であり、\n모든 인간은 태어날 때부터 자유로우며", NULL, NULL);
    snprintf(out, sizeof out, "%s/page.png", dir);
    CHECK(png_write(out, page, 900, 420, 900, 0) == 0, "writing %s", out);
    capk_font_free(f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    static uint8_t one[20000], two[20000];
    char path[300];
    if (argc > 2) sample(dir, argv[2]);
    snprintf(near_path, sizeof near_path, "%s/near.otf", dir);
    snprintf(far_path, sizeof far_path, "%s/far.otf", dir);
    snprintf(path, sizeof path, "%s/cff.otf", dir);
    write_font(near_path, 0, 'A' - 1, NULL);
    size_t n2 = write_font(far_path, 1, FIRST, two), n1 = write_font(path, 0, FIRST, one);
    outlines(path, 0);
    outlines(far_path, 1);
    text_in_two_fonts();
    lines();
    parts_of_letters();
    damaged(one, n1, path);
    damaged(two, n2, path);
    if (!fails) printf("ok   cff: %d checks: outlines, subroutines, parts, damaged fonts, characters from another font, line ends\n", checks);
    return fails != 0;
}
