/* runtime/emoji.c on the host, under ASan and UBSan. First what counts as one character, which
 * needs no font. Then the test writes a font of its own, with a color glyph for each kind of paint,
 * a ligature and a skin tone, and a second one with a flag as an image (sbix, then CBDT), and looks
 * at the pixels. Then the same fonts cut short and corrupted. Given a real emoji font, such as
 * Noto Color Emoji, it draws a page of it into DIR for a person to look at.
 *   emoji_test DIR [FONT.ttf] */
#define TEST "emoji"
#include "check.h"
#include "../runtime/emoji.c"
#include "png.h"
#include <stdio.h>
#define DONE() do { if (!fails) printf("ok   emoji: %d checks: characters of several code points, paints, images, ligatures, damaged fonts\n", checks); \
                    return fails != 0; } while (0)

int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }

/* the font matcher, faked: one path for a face and another for a flag */
static char face_path[256], flag_path[256];
struct AFont { const char *path; };
struct AFontMatcher { struct AFont font; };
static struct AFontMatcher matcher;
AFontMatcher *AFontMatcher_create(void) { return &matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)m; (void)w; (void)i; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text, const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)text; (void)run;
    matcher.font.path = n == 4 ? flag_path : face_path;
    return &matcher.font;
}
uint16_t AFont_getWeight(const AFont *f) { (void)f; return 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { return f->path; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

/* ------------------------------------------------------------------ writing a font */

typedef struct { uint8_t b[60000]; size_t n; } buf;
static void w8(buf *o, int v) { o->b[o->n++] = (uint8_t)v; }
static void w16(buf *o, int v) { w8(o, v >> 8); w8(o, v); }
static void w24(buf *o, int v) { w8(o, v >> 16); w16(o, v); }
static void w32(buf *o, uint32_t v) { w16(o, (int)(v >> 16)); w16(o, (int)(v & 0xffff)); }
static void set16(buf *o, size_t at, size_t v) { o->b[at] = (uint8_t)(v >> 8); o->b[at + 1] = (uint8_t)v; }
static void set24(buf *o, size_t at, size_t v) { o->b[at] = (uint8_t)(v >> 16); set16(o, at + 1, v); }
static void set32(buf *o, size_t at, size_t v) { set16(o, at, v >> 16); set16(o, at + 2, v); }
static void f214(buf *o, double v) { w16(o, (int)lround(v * 16384)); }

/* 1 a square of the whole em, 2 its middle; 3 on are blank, and pictures if COLR has them. The
   character U+1F600 + i is glyph FACE + i. */
enum { WHOLE = 1, MIDDLE, JOINER, TONE, RI_X, RI_Y, BLACK_FLAG, TAG_A, TAG_END, FACE = 10,
       SOLID = FACE, FAINT, LINEAR, SKEWED, RADIAL, SWEEP, MOVED, SCALED, TURNED, LAYERS, OTHER, INSIDE, SCREENED, NARROW,
       REPEAT, LOOP, PLAIN, LIGA, TONED, FLAG, SELECTOR, NGLYPHS };
#define CP(g) (0x1f600u + (unsigned)(g) - FACE)

static size_t paint_shape(buf *o, int g) { size_t at = o->n; w8(o, 10); w24(o, 6); w16(o, g); return at; }
static void paint_solid(buf *o, int color, double alpha) { w8(o, 2); w16(o, color); f214(o, alpha); }
static void stops(buf *o, int extend, int a, int b)     /* right after a gradient, whose size is its off24 */
{
    w8(o, extend); w16(o, 2);
    f214(o, 0); w16(o, a); f214(o, 1);
    f214(o, 1); w16(o, b); f214(o, 1);
}

static void write_paint(buf *o, int g)                  /* palette: 0 red, 1 green, 2 blue, 3 white */
{
    size_t at;
    switch (g) {
    case SOLID: paint_shape(o, WHOLE); paint_solid(o, 0, 1); break;
    case FAINT: paint_shape(o, WHOLE); paint_solid(o, 0, 0.5); break;
    case LINEAR: case SKEWED: case REPEAT:              /* left to right; SKEWED: its bands lean, by p2 */
        paint_shape(o, WHOLE);
        w8(o, 4); w24(o, 16);
        w16(o, 0); w16(o, 0); w16(o, g == REPEAT ? 250 : 1000); w16(o, 0); w16(o, g == SKEWED ? 1000 : 0); w16(o, 1000);
        stops(o, g == REPEAT ? 1 : 0, 0, 2);
        break;
    case RADIAL:
        paint_shape(o, WHOLE);
        w8(o, 6); w24(o, 16);
        w16(o, 500); w16(o, 500); w16(o, 0); w16(o, 500); w16(o, 500); w16(o, 500);
        stops(o, 0, 0, 2);
        break;
    case SWEEP:                                         /* from the right, counterclockwise all the way */
        paint_shape(o, WHOLE);
        w8(o, 8); w24(o, 12);
        w16(o, 500); w16(o, 500); f214(o, -1); f214(o, 1);
        stops(o, 0, 0, 2);
        break;
    case MOVED: w8(o, 14); w24(o, 8); w16(o, 250); w16(o, 0); paint_shape(o, MIDDLE); paint_solid(o, 1, 1); break;
    case SCALED:                                        /* half as wide, about the left of the middle */
        w8(o, 18); w24(o, 12); f214(o, 0.5); f214(o, 1); w16(o, 250); w16(o, 500);
        paint_shape(o, MIDDLE); paint_solid(o, 1, 1);
        break;
    case TURNED: w8(o, 24); w24(o, 6); f214(o, 0.5); paint_shape(o, WHOLE); paint_solid(o, 1, 1); break;  /* a quarter: off to the left */
    case LAYERS: w8(o, 1); w8(o, 2); w32(o, 0); break;
    case OTHER: w8(o, 11); w16(o, LAYERS); break;       /* another glyph's picture */
    case INSIDE: case SCREENED:                         /* the middle, in or over the whole */
        at = o->n;
        w8(o, 32); w24(o, 8); w8(o, g == INSIDE ? 5 : 13); w24(o, 0);
        paint_shape(o, WHOLE); paint_solid(o, 2, 1);
        set24(o, at + 5, o->n - at);
        paint_shape(o, MIDDLE); paint_solid(o, 0, 1);
        break;
    case NARROW: paint_shape(o, WHOLE); paint_solid(o, 1, 1); break;    /* its clip box is the left half */
    case LOOP: w8(o, 11); w16(o, LOOP); break;          /* itself: never ends */
    case LIGA: paint_shape(o, WHOLE); paint_solid(o, 2, 1); break;
    case TONED: paint_shape(o, WHOLE); paint_solid(o, 3, 1); break;
    case BLACK_FLAG: paint_shape(o, MIDDLE); paint_solid(o, 2, 1); break;
    case FLAG: paint_shape(o, WHOLE); paint_solid(o, 1, 1); break;
    }
}

static void square(buf *o, int x0, int y0, int x1, int y1)
{
    w16(o, 1); w16(o, x0); w16(o, y0); w16(o, x1); w16(o, y1);
    w16(o, 3); w16(o, 0);
    for (int i = 0; i < 4; i++) w8(o, 1);
    w16(o, x0); w16(o, x1 - x0); w16(o, 0); w16(o, x0 - x1);
    w16(o, y0); w16(o, 0); w16(o, y1 - y0); w16(o, 0);
}

static void ligature_table(buf *o)                      /* the glyphs of each, and what they make */
{
    static const int lig[][5] = { { SOLID, JOINER, FAINT, 0, LIGA }, { SOLID, TONE, 0, 0, TONED }, { BLACK_FLAG, TAG_A, TAG_END, 0, FLAG } };
    static const int first[] = { BLACK_FLAG, SOLID }, from[] = { 2, 0 }, count[] = { 1, 2 };
    w32(o, 0x10000); w16(o, 0); w16(o, 0); w16(o, 10);  /* no scripts or features: the lookups alone */
    w16(o, 1); w16(o, 4);
    w16(o, 4); w16(o, 0); w16(o, 1); w16(o, 8);
    size_t sub = o->n;
    w16(o, 1); w16(o, 10); w16(o, 2); w16(o, 0); w16(o, 0);
    w16(o, 1); w16(o, 2); w16(o, first[0]); w16(o, first[1]);
    for (int i = 0; i < 2; i++) {
        set16(o, sub + 6 + 2 * (size_t)i, o->n - sub);
        size_t list = o->n;
        w16(o, count[i]);
        for (int k = 0; k < count[i]; k++) w16(o, 0);
        for (int k = 0; k < count[i]; k++) {
            const int *l = lig[from[i] + k];
            int n = l[2] ? 3 : 2;
            set16(o, list + 2 + 2 * (size_t)k, o->n - list);
            w16(o, l[4]); w16(o, n);
            for (int j = 1; j < n; j++) w16(o, l[j]);
        }
    }
}

static void colr_table(buf *o)
{
    static const int has[] = { BLACK_FLAG, SOLID, FAINT, LINEAR, SKEWED, RADIAL, SWEEP, MOVED, SCALED, TURNED, LAYERS, OTHER,
                               INSIDE, SCREENED, NARROW, REPEAT, LOOP, LIGA, TONED, FLAG };
    int n = (int)(sizeof has / sizeof *has);
    w16(o, 1); w16(o, 0); w32(o, 0); w32(o, 0); w16(o, 0);
    w32(o, 34); w32(o, 0); w32(o, 0); w32(o, 0); w32(o, 0);
    size_t base = o->n;
    w32(o, (uint32_t)n);
    for (int i = 0; i < n; i++) { w16(o, has[i]); w32(o, 0); }
    for (int i = 0; i < n; i++) { set32(o, base + 6 + 6 * (size_t)i, o->n - base); write_paint(o, has[i]); }
    size_t layers = o->n;
    set32(o, 18, layers);
    w32(o, 2); w32(o, 0); w32(o, 0);
    set32(o, layers + 4, o->n - layers); paint_shape(o, WHOLE); paint_solid(o, 1, 1);
    set32(o, layers + 8, o->n - layers); paint_shape(o, MIDDLE); paint_solid(o, 0, 1);
    size_t clips = o->n;
    set32(o, 22, clips);
    w8(o, 1); w32(o, 1); w16(o, NARROW); w16(o, NARROW); w24(o, 12);
    w8(o, 1); w16(o, 0); w16(o, 0); w16(o, 500); w16(o, 1000);
}

/* an 8 x 8 PNG: blue at the top, green at the bottom */
static size_t flag_png(const char *dir, uint8_t *d, size_t room)
{
    uint32_t px[64];
    char path[256];
    for (int i = 0; i < 64; i++) px[i] = i < 32 ? RGB(0, 0, 255) : RGB(0, 255, 0);
    snprintf(path, sizeof path, "%s/flag8.png", dir);
    CHECK(png_write(path, px, 8, 8, 8, 1) == 0, "writing %s", path);
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(d, 1, room, f) : 0;
    if (f) fclose(f);
    return n;
}

enum { PAINTED, SBIX, CBDT };
static size_t write_font(int kind, const char *dir, const char *path, uint8_t *copy)
{
    static buf t[12], all;
    static const char *const names[] = { "head", "hhea", "maxp", "hmtx", "cmap", "loca", "glyf", "GSUB", "COLR", "CPAL", "CBLC", "CBDT" };
    static uint8_t png[4000];
    size_t np = kind ? flag_png(dir, png, sizeof png) : 0;
    memset(t, 0, sizeof t);
    memset(&all, 0, sizeof all);
    buf *head = &t[0], *hhea = &t[1], *maxp = &t[2], *hmtx = &t[3], *cmap = &t[4], *loca = &t[5], *glyf = &t[6];
    head->n = 54; set16(head, 18, 1000); set16(head, 50, 1);
    hhea->n = 36; set16(hhea, 4, 1000); set16(hhea, 34, 1);
    maxp->n = 6; set16(maxp, 4, NGLYPHS);
    w16(hmtx, 1000); w16(hmtx, 0);
    for (int g = 1; g < NGLYPHS; g++) w16(hmtx, 0);
    static const struct { unsigned cp; int g; } map[] = {
        { 'A', WHOLE }, { 0x200d, JOINER }, { 0x2764, SOLID }, { 0x1f1fd, RI_X }, { 0x1f1fe, RI_Y }, { 0x1f3f4, BLACK_FLAG }, { 0x1f3fb, TONE },
    };                                                  /* and SELECTOR, which no ligature mentions */
    w16(cmap, 0); w16(cmap, 1); w16(cmap, 3); w16(cmap, 10); w32(cmap, 12);
    int n = (int)(sizeof map / sizeof *map), from = kind ? 3 : 0, to = kind ? 5 : n;      /* the flag font has only flags */
    w16(cmap, 12); w16(cmap, 0); w32(cmap, 0); w32(cmap, 0); w32(cmap, (uint32_t)(to - from + (kind ? 0 : 4)));
    for (int i = from; i < to; i++) {
        if (map[i].cp == 0x1f1fd && !kind) { w32(cmap, AS_EMOJI); w32(cmap, AS_EMOJI); w32(cmap, SELECTOR); }
        w32(cmap, map[i].cp); w32(cmap, map[i].cp); w32(cmap, (uint32_t)map[i].g);
    }
    if (!kind) {
        w32(cmap, CP(FACE)); w32(cmap, CP(PLAIN)); w32(cmap, FACE);
        w32(cmap, 0xe0061); w32(cmap, 0xe0061); w32(cmap, TAG_A);
        w32(cmap, 0xe007f); w32(cmap, 0xe007f); w32(cmap, TAG_END);
    }
    for (int g = 0; g <= NGLYPHS; g++) {
        w32(loca, (uint32_t)glyf->n);
        if (g == WHOLE) square(glyf, 0, 0, 1000, 1000);
        if (g == MIDDLE || g == PLAIN) square(glyf, 250, 250, 750, 750);
        if (g == RI_X && kind) square(glyf, 100, -200, 900, 800);
    }
    if (!kind) {
        ligature_table(&t[7]);
        colr_table(&t[8]);
        buf *p = &t[9];
        static const uint8_t bgra[] = { 0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255 };
        w16(p, 0); w16(p, 4); w16(p, 1); w16(p, 4); w32(p, 14); w16(p, 0);
        for (size_t i = 0; i < sizeof bgra; i++) w8(p, bgra[i]);
    } else {
        buf *g = &t[7];                                 /* X, Y -> X's glyph */
        w32(g, 0x10000); w16(g, 0); w16(g, 0); w16(g, 10); w16(g, 1); w16(g, 4);
        w16(g, 7); w16(g, 0); w16(g, 1); w16(g, 8);     /* an extension, as the phone's has */
        w16(g, 1); w16(g, 4); w32(g, 8);
        w16(g, 1); w16(g, 8); w16(g, 1); w16(g, 14); w16(g, 1); w16(g, 1); w16(g, RI_X);
        w16(g, 1); w16(g, 4); w16(g, RI_X); w16(g, 2); w16(g, RI_Y);
    }
    if (kind == SBIX) {
        buf *s = &t[8];
        w16(s, 1); w16(s, 1); w32(s, 1); w32(s, 12);
        w16(s, 10); w16(s, 72);                         /* 10 pixels per em */
        size_t start = 4 + 4 * (NGLYPHS + 1);
        for (int g = 0; g <= NGLYPHS; g++) w32(s, (uint32_t)(start + (g > RI_X ? 8 + np : 0)));
        w16(s, 0); w16(s, 2);                           /* 2 up from the lower left of the glyph's box: at 0 */
        w32(s, 0x706e6720);
        for (size_t i = 0; i < np; i++) w8(s, png[i]);
    } else if (kind == CBDT) {
        buf *c = &t[10], *d = &t[11];
        w32(c, 0x30000); w32(c, 1);
        w32(c, 56); w32(c, 24); w32(c, 1); w32(c, 0);
        for (int i = 0; i < 24; i++) w8(c, 0);
        w16(c, RI_X); w16(c, RI_X); w8(c, 10); w8(c, 10); w8(c, 32); w8(c, 1);
        w16(c, RI_X); w16(c, RI_X); w32(c, 8);
        w16(c, 1); w16(c, 17); w32(c, 4); w32(c, 0); w32(c, (uint32_t)(9 + np));
        w32(d, 0x30000);
        w8(d, 8); w8(d, 8); w8(d, 1); w8(d, 8); w8(d, 10); w32(d, (uint32_t)np);
        for (size_t i = 0; i < np; i++) w8(d, png[i]);
    }
    int nt = 0;
    for (int i = 0; i < 12; i++) nt += t[i].n > 0;
    w32(&all, 0x10000); w16(&all, nt); w16(&all, 0); w16(&all, 0); w16(&all, 0);
    size_t at = 12 + 16 * (size_t)nt;
    for (int i = 0; i < 12; i++) {
        if (!t[i].n) continue;
        const char *name = i == 8 && kind == SBIX ? "sbix" : names[i];
        for (int k = 0; k < 4; k++) w8(&all, name[k]);
        w32(&all, 0); w32(&all, (uint32_t)at); w32(&all, (uint32_t)t[i].n);
        at += t[i].n;
    }
    for (int i = 0; i < 12; i++) { memcpy(all.b + all.n, t[i].b, t[i].n); all.n += t[i].n; }
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(all.b, 1, all.n, f) == all.n, "writing %s", path);
    if (f) fclose(f);
    if (copy) memcpy(copy, all.b, all.n);
    return all.n;
}

/* ------------------------------------------------------------------ characters */

static const char *put_cps(const unsigned *cp, int n)
{
    static char s[200];
    int k = 0;
    for (int i = 0; i < n; i++) k += capk_utf8_put(s + k, cp[i]);
    s[k] = 0;
    return s;
}

static void characters(void)
{
    static const struct { const char *s; int n; } whole[] = {   /* each: one character of n code points */
        { "a", 1 }, { "e\u0301", 2 }, { "\u00e9", 1 }, { "o\u0302\u0323", 3 }, { "\u4e2d", 1 },
        { "\U0001F600", 1 }, { "\U0001F44D\U0001F3FD", 2 }, { "\u2764\uFE0F", 2 }, { "1\uFE0F\u20E3", 3 }, { "#\u20E3", 2 },
        { "\U0001F1FA\U0001F1F3", 2 }, { "\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466", 7 },
        { "\U0001F469\U0001F3FE\u200D\U0001F680", 4 }, { "\U0001F3F3\uFE0F\u200D\U0001F308", 4 }, { "\U0001F937\u200D\u2642\uFE0F", 4 },
        { "\U0001F3F4\U000E0067\U000E0062\U000E0065\U000E006E\U000E0067\U000E007F", 7 }, { "\n", 1 },
    };
    int n = (int)(sizeof whole / sizeof *whole);
    char s[200];
    for (int i = 0; i < n; i++)
        for (int k = 0; k < n; k++) {                   /* any two side by side stay two */
            int both = whole[i].n == 1 && whole[k].n == 1 && i == k;
            size_t a = strlen(whole[i].s), b = strlen(whole[k].s);
            snprintf(s, sizeof s, "%s%s", whole[i].s, whole[k].s);
            CHECK(capk_char_next(s, 0) == a && capk_char_next(s, a) == a + b, "%s: %zu %zu, not %zu %zu", s, capk_char_next(s, 0), capk_char_next(s, a), a, b);
            for (size_t at = 0; at <= a + b; at++) {
                size_t want = at == a + b ? at : at >= a ? a : 0;
                CHECK(capk_char_start(s, at) == want, "%s: byte %zu is in the one at %zu, not %zu (%d)", s, at, want, capk_char_start(s, at), both);
            }
        }
    /* flags are pairs from the first letter on; a lone one stands alone */
    const char *five = "\U0001F1FA\U0001F1F3\U0001F1FA\U0001F1F3\U0001F1FA";
    CHECK(capk_char_next(five, 8) == 16 && capk_char_next(five, 16) == 20 && capk_char_start(five, 12) == 8 && capk_char_start(five, 19) == 16, "pairs of letters");
    CHECK(capk_char_next("a\u200Db", 0) == 4 && capk_char_next("a\U0001F3FD", 0) == 1, "a joiner or a tone after a letter");
    CHECK(capk_char_next("", 0) == 0 && capk_char_start("", 0) == 0 && capk_char_next("ab", 2) == 2, "at the end");

    /* whatever the text, next and start agree, and only move forward */
    static const unsigned some[] = { 'a', ' ', '\n', 0x301, ZWJ, AS_EMOJI, AS_TEXT, KEYCAP, 0x1f1fa, 0x1f1f3, 0x1f600, 0x1f3fd, 0x2764, 0xe0061, 0xe007f, 0x4e2d, 0xfffd };
    srand(3);
    for (int round = 0; round < 3000; round++) {
        unsigned cp[14];
        int len = 1 + rand() % 14, bad = 0;
        for (int i = 0; i < len; i++) cp[i] = some[rand() % (int)(sizeof some / sizeof *some)];
        snprintf(s, sizeof s, "%s", put_cps(cp, len));
        if (round % 4 == 0) s[(size_t)rand() % strlen(s)] = (char)(rand() % 255 + 1);       /* not even UTF-8 */
        for (size_t at = 0, next; s[at] && !bad; at = next) {
            next = capk_char_next(s, at);
            bad = next <= at || next > strlen(s);
            for (size_t b = at; !bad && b < next; b++) bad = round % 4 && capk_char_start(s, b) != at;
        }
        CHECK(!bad, "round %d: %s", round, s);
    }
}

/* ------------------------------------------------------------------ pictures */

#define W 200
static uint32_t px[W * W];
static capk_canvas canvas = { px, W, W, W };
static void clear(uint32_t v) { for (int i = 0; i < W * W; i++) px[i] = v; }
static int is(int x, int y, int r, int g, int b, int by)
{
    uint32_t v = px[y * W + x];
    return abs((int)(v & 255) - r) <= by && abs((int)(v >> 8 & 255) - g) <= by && abs((int)(v >> 16 & 255) - b) <= by && v >> 24 == 255;
}
#define PIXEL(x, y, r, g, b, by, what) \
    CHECK(is(x, y, r, g, b, by), "%s: pixel %d,%d is %d %d %d, not %d %d %d", what, x, y, (int)(px[(y) * W + (x)] & 255), \
          (int)(px[(y) * W + (x)] >> 8 & 255), (int)(px[(y) * W + (x)] >> 16 & 255), r, g, b)

/* glyph g's character at 20, 20 to 120, 120, on white */
static void show(capk_font *f, int g)
{
    unsigned cp = CP(g);
    clear(RGB(255, 255, 255));
    int w = capk_font_text(&canvas, f, 20, 20, 100, RGB(0, 0, 0), put_cps(&cp, 1));
    CHECK(w == 100, "glyph %d moves the pen %d", g, w);
}

static void pictures(capk_font *f)
{
    show(f, SOLID); PIXEL(21, 21, 255, 0, 0, 0, "solid"); PIXEL(119, 119, 255, 0, 0, 0, "solid"); PIXEL(121, 60, 255, 255, 255, 0, "solid");
    show(f, FAINT); PIXEL(70, 70, 255, 128, 128, 1, "half see-through");
    show(f, LINEAR); PIXEL(20, 70, 254, 0, 1, 3, "linear"); PIXEL(70, 30, 128, 0, 128, 3, "linear"); PIXEL(118, 110, 3, 0, 252, 3, "linear");
    show(f, SKEWED);                                    /* bands along p0 to p2, a diagonal: the same up there as at the start */
    PIXEL(118, 21, 254, 0, 1, 5, "leaning"); PIXEL(118, 70, 128, 0, 128, 5, "leaning"); PIXEL(118, 118, 5, 0, 250, 5, "leaning"); PIXEL(22, 21, 255, 0, 0, 5, "leaning");
    show(f, REPEAT); PIXEL(33, 70, 117, 0, 138, 6, "repeating"); PIXEL(58, 70, 117, 0, 138, 6, "repeating"); PIXEL(47, 70, 230, 0, 25, 8, "repeating");
    show(f, RADIAL); PIXEL(70, 70, 254, 0, 1, 5, "radial"); PIXEL(95, 70, 127, 0, 128, 5, "radial"); PIXEL(22, 22, 0, 0, 255, 0, "radial");
    show(f, SWEEP);
    PIXEL(118, 68, 253, 0, 2, 4, "sweep"); PIXEL(70, 25, 191, 0, 64, 4, "sweep, a quarter up"); PIXEL(25, 70, 127, 0, 128, 4, "sweep"); PIXEL(70, 115, 64, 0, 191, 4, "sweep");
    show(f, MOVED); PIXEL(72, 70, 0, 255, 0, 0, "moved"); PIXEL(118, 70, 0, 255, 0, 0, "moved"); PIXEL(68, 70, 255, 255, 255, 0, "moved");
    show(f, SCALED); PIXEL(46, 70, 0, 255, 0, 0, "scaled"); PIXEL(69, 70, 0, 255, 0, 0, "scaled"); PIXEL(71, 70, 255, 255, 255, 0, "scaled");
    show(f, TURNED); PIXEL(18, 70, 0, 255, 0, 0, "turned about its pen"); PIXEL(22, 70, 255, 255, 255, 0, "turned");
    show(f, LAYERS); PIXEL(25, 25, 0, 255, 0, 0, "layers"); PIXEL(70, 70, 255, 0, 0, 0, "layers");
    show(f, OTHER); PIXEL(25, 25, 0, 255, 0, 0, "another's"); PIXEL(70, 70, 255, 0, 0, 0, "another's");
    show(f, INSIDE); PIXEL(70, 70, 0, 0, 255, 0, "source in"); PIXEL(25, 25, 255, 255, 255, 0, "source in");
    show(f, SCREENED); PIXEL(70, 70, 255, 0, 255, 1, "screen"); PIXEL(25, 25, 0, 0, 255, 1, "screen");
    show(f, NARROW); PIXEL(68, 70, 0, 255, 0, 0, "clipped"); PIXEL(72, 70, 255, 255, 255, 0, "clipped");
    show(f, LOOP); PIXEL(70, 70, 255, 255, 255, 0, "a loop");

    /* the text's alpha is the picture's too */
    unsigned cp = CP(SOLID);
    clear(RGB(255, 255, 255));
    capk_font_text(&canvas, f, 20, 20, 100, 0x80000000u, put_cps(&cp, 1));
    PIXEL(70, 70, 255, 127, 127, 1, "faint text");
    /* partly off every side, and far off */
    for (int x = -150; x <= 250; x += 50)
        for (int y = -150; y <= 250; y += 50) capk_font_text(&canvas, f, x, y, 100, RGB(0, 0, 0), put_cps(&cp, 1));
    /* more sizes than are kept, and the largest */
    for (int size = 1; size < 700; size++) capk_font_text(&canvas, f, 0, 0, size, RGB(0, 0, 0), put_cps(&cp, 1));
    capk_font_text(&canvas, f, 0, 0, 5000, RGB(0, 0, 0), put_cps(&cp, 1));
}

/* ------------------------------------------------------------------ in text */

static void in_text(capk_font *f, const char *how)
{
#define FACE_1 "\U0001F600"
#define FAMILY FACE_1 "\u200D\U0001F601"
    static const struct { const char *s; int w; } t[] = {
        { FACE_1, 100 }, { FAMILY, 100 }, { FACE_1 "\U0001F3FB", 100 }, { FACE_1 FACE_1, 200 }, { FACE_1 "\uFE0F", 100 }, { FACE_1 "\uFE0F\u200D\U0001F601\uFE0F", 100 },
        { FACE_1 "\u200D" FACE_1, 200 },                /* no such ligature: two, and nothing for the joiner */
        { "\U0001F3F4", 100 }, { "\U0001F3F4\U000E0061\U000E007F", 100 }, { "\U0001F1FD\U0001F1FE", 100 },
    };
    for (int i = 0; i < (int)(sizeof t / sizeof *t); i++) {
        int w = capk_font_width(f, 100, t[i].s);
        CHECK(w == t[i].w, "%s: %s is %d wide, not %d", how, t[i].s, w, t[i].w);
    }
    clear(RGB(255, 255, 255));
    capk_font_text(&canvas, f, 0, 0, 100, RGB(0, 0, 0), FAMILY);
    PIXEL(50, 50, 0, 0, 255, 0, "joined");
    capk_font_text(&canvas, f, 0, 0, 100, RGB(0, 0, 0), FACE_1 "\U0001F3FB");
    PIXEL(50, 50, 255, 255, 255, 0, "a skin tone");
    capk_font_text(&canvas, f, 0, 0, 100, RGB(0, 0, 0), "\U0001F3F4\U000E0061\U000E007F");
    PIXEL(50, 50, 0, 255, 0, 0, "a region's flag");
    capk_font_text(&canvas, f, 0, 0, 100, RGB(0, 0, 0), "\u2764\uFE0F");
    PIXEL(50, 50, 255, 0, 0, 0, "a heart in color");

    /* a character's bytes are one step, and the steps add up to the width */
    const char *s = "A" FAMILY "A" FACE_1, *p = s, *end = s + strlen(s);
    int sum = 0, steps = 0;
    while (p < end) { sum += capk_font_step(f, 100, &p, end); steps++; }
    CHECK(steps == 4 && (sum + 32) / 64 == capk_font_width(f, 100, s), "%s: %d steps, %d", how, steps, sum);
    CHECK(capk_font_advance(f, 100, 0x1f600) == 6400 && !capk_font_advance(f, 100, 0) && !capk_font_advance(f, 100, AS_EMOJI), "%s: advances", how);

    /* never broken inside one */
    const char *three = FAMILY FAMILY FAMILY;
    int one = (int)strlen(FAMILY), all = (int)strlen(three);
    for (int w = 50; w < 300; w += 10) {
        int at = capk_font_break(f, 100, w, three, 0, all), want = w < 200 ? 1 : 2;
        CHECK(at == want * one, "%s: a break at %d in %d", how, at, w);
    }
    int cx, cy;
    capk_box b = { 0, 0, 150, 1000 };
    const char *rest = capk_font_wrap(NULL, f, b, 100, 0, three, &cx, &cy);
    CHECK(!*rest && cx == 100 && cy == 2 * capk_font_line(f, 100), "%s: wrapped to %d, %d", how, cx, cy);
    CHECK(capk_font_cut(NULL, f, 0, 0, 300, 100, 0, three) == 300, "%s: cut", how);
}

/* the flag font: an image, its top blue and its bottom green, 80 x 80 at 100 pixels */
static void flags(const char *how, int left)
{
    const char *flag = "\U0001F1FD\U0001F1FE";
    clear(RGB(255, 255, 255));
    CHECK(capk_font_text(&canvas, NULL, 20, 20, 100, RGB(0, 0, 0), flag) == 100, "%s: the width", how);
    int base = 20 + capk_font_ascent(NULL, 100);
    PIXEL(20 + left + 40, base - 70, 0, 0, 255, 0, how);
    PIXEL(20 + left + 40, base - 10, 0, 255, 0, 0, how);
    PIXEL(20 + left + 40, base - 82, 255, 255, 255, 0, how);
    PIXEL(20 + left + 40, base + 2, 255, 255, 255, 0, how);
    PIXEL(20 + left - 2, base - 40, 255, 255, 255, 0, how);
    PIXEL(20 + left + 82, base - 40, 255, 255, 255, 0, how);
    capk_font_text(&canvas, NULL, 20, 20, 5, RGB(0, 0, 0), flag);     /* and smaller than the image */
}

static void forget(void)                                /* every picture; the fonts stay open */
{
    for (int i = 0; kept && i < KEPT; i++) if (kept[i].f) capk_image_free(&kept[i].c);
    free(kept);
    kept = NULL;
    nkept = 0;
    kept_bytes = 0;
}

/* a font that is not what it says: whatever it does, no bad read, and it ends */
static void damaged(const uint8_t *d, size_t n, const char *path, int kind)
{
    static uint8_t copy[60000];
    unsigned flag[] = { 0x1f1fd, 0x1f1fe }, joined[] = { 0x1f600, ZWJ, 0x1f601 }, region[] = { 0x1f3f4, 0xe0061, 0xe007f };
    int opened = 0;
    srand(7);
    for (int round = 0; round < 1500; round++) {
        memcpy(copy, d, n);
        size_t len = n;
        if (round % 3 == 0) len = (size_t)rand() % n;
        else for (int i = 0; i < 1 + round % 8; i++) copy[12 + (size_t)rand() % (n - 12)] = (uint8_t)(rand() % 3 ? rand() : 255);
        FILE *o = fopen(path, "wb");
        if (o) { fwrite(copy, 1, len, o); fclose(o); }
        capk_font *f = capk__font_file(path, 0, 1);
        if (!f) continue;
        opened++;
        glyphs s;
        if (kind) shape(f, flag, 2, &s);
        else { shape(f, joined, 3, &s); shape(f, region, 3, &s); }
        for (int g = 0; g < NGLYPHS && g < f->nglyphs; g++) {
            const picture *p = get(f, g, 24, RGB(1, 2, 3));
            if (p) draw(&canvas, p, 100, 100, 200);
        }
        forget();
        capk_font_free(f);
    }
    CHECK(opened > 200, "only %d damaged fonts opened", opened);
}

/* a page of a real font */
static void sample(const char *dir)
{
    static const char *const rows[] = {
        "\U0001F600\U0001F602\U0001F60D\U0001F914\U0001F62D\U0001F973\U0001F631\U0001F480",
        "\U0001F44D\U0001F44D\U0001F3FB\U0001F44D\U0001F3FD\U0001F44D\U0001F3FF\U0001F937\u200D\u2642\uFE0F\U0001F469\U0001F3FE\u200D\U0001F680\U0001F468\u200D\U0001F469\u200D\U0001F467\U0001F9D1\u200D\U0001F33E",
        "\U0001F1FA\U0001F1F3\U0001F1E7\U0001F1F7\U0001F1EF\U0001F1F5\U0001F1F3\U0001F1F5\U0001F3F4\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F\U0001F3F3\uFE0F\u200D\U0001F308\U0001F3F4\u200D\u2620\uFE0F\U0001F3C1",
        "1\uFE0F\u20E3#\uFE0F\u20E3\u2764\uFE0F\u2705\u26A0\uFE0F\u2615\U0001F355\U0001F308",
    };
    static uint32_t page[720 * 400];
    capk_canvas c = { page, 720, 400, 720 };
    char path[300];
    capk_clear(&c, RGB(255, 255, 255));
    for (int i = 0; i < 4; i++) {
        int w = capk_font_text(&c, NULL, 10, 100 * i, 64, RGB(0, 0, 0), rows[i]), each = capk_font_width(NULL, 64, rows[0]) / 8;
        CHECK(abs(w - 8 * each) <= 8, "row %d is %d wide, not 8 emoji of %d", i, w, each);
    }
    snprintf(path, sizeof path, "%s/page.png", dir);
    CHECK(png_write(path, page, 720, 400, 720, 0) == 0, "writing %s", path);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    static uint8_t painted[60000], sbix[60000], cbdt[60000];
    char path[256];
    characters();
    if (argc > 2) {                                     /* the fonts are looked up once: a run of its own */
        snprintf(face_path, sizeof face_path, "%s", argv[2]);
        snprintf(flag_path, sizeof flag_path, "%s", argv[2]);
        sample(dir);
        DONE();
    }
    snprintf(face_path, sizeof face_path, "%s/painted.ttf", dir);
    snprintf(flag_path, sizeof flag_path, "%s/sbix.ttf", dir);
    size_t np = write_font(PAINTED, dir, face_path, painted), ns = write_font(SBIX, dir, flag_path, sbix);
    capk_font *f = capk_font_file(face_path, 0);        /* its squares are the text's letters */
    CHECK(f != NULL, "the font does not open as a text font");
    if (!f) DONE();
    pictures(f);
    in_text(f, "a TrueType font");
    in_text(NULL, "the 5x7 font");
    flags("sbix", 10);
    /* a heart that the text's font has is the text's, unless asked for in color */
    capk_font *own = capk_font_file(face_path, 0);
    CHECK(capk__emoji(NULL, own, 0, 0, 100, 0, "\u2764", 3) == -1 && capk__emoji(NULL, NULL, 0, 0, 100, 0, "\u2764", 3) == 6400 &&
          capk__emoji(NULL, own, 0, 0, 100, 0, "\u2764\uFE0F", 6) == 6400 && capk__emoji(NULL, NULL, 0, 0, 100, 0, "\u2764\uFE0E", 6) == -1 &&
          capk__emoji(NULL, NULL, 0, 0, 100, 0, "1", 1) == -1, "which are emoji");
    capk_font_free(own);

    snprintf(path, sizeof path, "%s/cbdt.ttf", dir);
    size_t nc = write_font(CBDT, dir, path, cbdt);
    set *s = (set *)(uintptr_t)fonts();                 /* the same flag in the older way */
    forget();
    capk_font_free(s->f[1]);
    s->f[1] = capk__font_file(path, 0, 1);
    CHECK(s->f[1] != NULL, "the CBDT font does not open");
    flags("CBDT", 10);

    snprintf(path, sizeof path, "%s/damaged.ttf", dir);
    damaged(painted, np, path, PAINTED);
    damaged(sbix, ns, path, SBIX);
    damaged(cbdt, nc, path, CBDT);
    forget();
    capk_font_free(f);
    DONE();
}
