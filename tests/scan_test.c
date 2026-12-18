/* Host-side test of QR codes and barcodes under ASan/UBSan: runtime/qr.c's codes are, module for
 * module, what another encoder (python-qrcode) makes; apps/scan reads them back in every size, also
 * damaged; and it finds them, and barcodes drawn here, in pictures as a camera would take them:
 * turned, tilted, blurred, noisy, unevenly lit, several at once, light on dark, mirrored. Pictures
 * of nothing have no codes in them.
 * scan_test DIR leaves the pictures that failed in DIR. SCAN_STATS=1 prints how many were read. */
#define TEST "scan"
#include "check.h"
#include "codes.h"
#include "png.h"
#include <math.h>
#include <string.h>
#include <time.h>

static const char *dir;
static uint32_t seed = 1;
#ifndef PHOTOS
#define PHOTOS 4                        /* of each kind */
#endif
static int rnd(int n) { seed = seed * 1664525 + 1013904223; return (int)((seed >> 8) % (uint32_t)n); }
static float unit(void) { return (float)rnd(10000) / 10000; }

/* ------------------------------------------------------------------ the encoder */

static capk_qr q;
static char text[CODE_TEXT];

static uint32_t hash(void)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < q.size * q.size; i++) h = (h ^ q.m[i]) * 16777619u;
    return h;
}

static void test_known(void)
{
    /* the hashes are of grids that python-qrcode 8.3.1 makes too, given the version, level and mask */
    static const struct { const char *text; int repeat, size; uint32_t hash; } t[] = {
        { "https://example.com/", 1, 25, 0xc7142d29 },
        { "HELLO WORLD", 1, 21, 0xf584476d },
        { "0123456789", 4, 21, 0x51a6f2fd },
        { "Gr\xc3\xbc\xc3\x9f" "e aus K\xc3\xb6ln", 1, 21, 0xc2c0b44f },
        { "abcdefghij", 20, 53, 0x1b08b2f9 },
        { "abcdefghij", 295, 177, 0x25f3bcf7 },
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        *text = 0;
        for (int k = 0; k < t[i].repeat; k++) strcat(text, t[i].text);
        CHECK(!capk_qr_make(&q, text) && q.size == t[i].size && hash() == t[i].hash,
              "%s x %d: size %d, hash 0x%08x", t[i].text, t[i].repeat, q.size, hash());
    }
    memset(text, '7', 7090);
    text[7090] = 0;
    CHECK(capk_qr_make(&q, text) == -1 && q.size == 0, "7090 digits fit");
    text[7089] = 0;
    CHECK(!capk_qr_make(&q, text) && q.size == 177, "7089 digits do not fit");
    memset(text, 'x', 2954);
    text[2954] = 0;
    CHECK(capk_qr_make(&q, text) == -1, "2954 bytes fit");
}

static void random_text(int kind, int n)
{
    static const char alnum[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    for (int i = 0; i < n; i++)
        text[i] = kind == 0 ? (char)('0' + rnd(10)) : kind == 1 ? alnum[rnd(45)] : (char)(33 + rnd(94));
    text[n] = 0;
}

static void test_read(void)
{
    static char back[CODE_TEXT];
    static const int most[3] = { 7089, 4296, 2953 };
    for (int i = 0; i < 150; i++) {
        int kind = i % 3, n = i < 30 ? i + 1 : 1 + (most[kind] - 1) * (i - 29) / 120;
        random_text(kind, n);
        CHECK(!capk_qr_make(&q, text) && qr_read(q.m, q.size, back) == n && !strcmp(text, back),
              "%d characters of kind %d, size %d: read as %.40s", n, kind, q.size, back);
        /* damage within what is always repaired: a corner of it, as dirt would be */
        int d = q.size / 12;
        for (int y = 0; y < d; y++)
            for (int x = 0; x < d; x++) q.m[(q.size - 1 - y) * q.size + q.size - 1 - x] = 1;
        CHECK(qr_read(q.m, q.size, back) == n && !strcmp(text, back), "damaged, size %d", q.size);
    }
    /* nonsense: no crash, and nearly never a text */
    int read = 0;
    for (int i = 0; i < 300; i++) {
        int size = 17 + 4 * (1 + rnd(40));
        for (int k = 0; k < size * size; k++) q.m[k] = (uint8_t)rnd(2);
        read += qr_read(q.m, size, back) >= 0;
    }
    CHECK(read == 0, "%d of 300 grids of noise were read", read);
}

/* ------------------------------------------------------------------ barcodes, drawn */

typedef struct { int w, h; uint8_t *px; } sheet;        /* what is photographed: 0 dark, 255 light */

static char widths[1024];                               /* of bars and spaces in turn, the first a bar */

static void ean(const char *d)                          /* 13, 8, or 7 + the check for UPC-E */
{
    static const char *const L[10] = { "3211", "2221", "2122", "1411", "1132", "1231", "1114", "1312", "1213", "3112" };
    static const char *const first[10] = { "LLLLLL", "LLGLGG", "LLGGLG", "LLGGGL", "LGLLGG", "LGGLLG", "LGGGLL",
                                           "LGLGLG", "LGLGGL", "LGGLGL" };
    static const char *const upce[10] = { "GGGLLL", "GGLGLL", "GGLLGL", "GGLLLG", "GLGGLL", "GLLGGL", "GLLLGG",
                                          "GLGLGL", "GLGLLG", "GLLGLG" };
    int n = (int)strlen(d), half = n == 13 ? 6 : 4, at = n == 13, e = n == 9;
    const char *forms = e ? upce[d[7] - '0'] : n == 13 ? first[d[0] - '0'] : "LLLL";
    strcpy(widths, "111");
    if (e) { half = 6; at = 1; }
    for (int i = 0; i < (e ? 6 : 2 * half); i++) {
        const char *w = L[d[at + i] - '0'];
        if (i == half) strcat(widths, "11111");
        if (i < half && (forms[i] == 'G')) for (int k = 3; k >= 0; k--) strncat(widths, w + k, 1);
        else strcat(widths, w);
    }
    strcat(widths, e ? "111111" : "111");
}

static void code39(const char *s)
{
    static const char set[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-. $/+%*";
    static const char *const wide[44] = {
        "000110100", "100100001", "001100001", "101100000", "000110001", "100110000", "001110000", "000100101",
        "100100100", "001100100", "100001001", "001001001", "101001000", "000011001", "100011000", "001011000",
        "000001101", "100001100", "001001100", "000011100", "100000011", "001000011", "101000010", "000010011",
        "100010010", "001010010", "000000111", "100000110", "001000110", "000010110", "110000001", "011000001",
        "111000000", "010010001", "110010000", "011010000", "010000101", "110000100", "011000100", "010101000",
        "010100010", "010001010", "000101010", "010010100" };
    char t[100];
    snprintf(t, sizeof t, "*%s*", s);
    *widths = 0;
    for (char *p = t; *p; p++) {
        const char *w = wide[strchr(set, *p) - set];
        for (int i = 0; i < 9; i++) strcat(widths, w[i] == '1' ? "3" : "1");
        if (p[1]) strcat(widths, "1");
    }
}

/* Code 128: the symbols' numbers, the start one first; the check and the stop are added */
static const char *const c128[107] = {
    "212222", "222122", "222221", "121223", "121322", "131222", "122213", "122312", "132212", "221213", "221312",
    "231212", "112232", "122132", "122231", "113222", "123122", "123221", "223211", "221132", "221231", "213212",
    "223112", "312131", "311222", "321122", "321221", "312212", "322112", "322211", "212123", "212321", "232121",
    "111323", "131123", "131321", "112313", "132113", "132311", "211313", "231113", "231311", "112133", "112331",
    "132131", "113123", "113321", "133121", "313121", "211331", "231131", "213113", "213311", "213131", "311123",
    "311321", "331121", "312113", "312311", "332111", "314111", "221411", "431111", "111224", "111422", "121124",
    "121421", "141122", "141221", "112214", "112412", "122114", "122411", "142112", "142211", "241211", "221114",
    "413111", "241112", "134111", "111242", "121142", "121241", "114212", "124112", "124211", "411212", "421112",
    "421211", "212141", "214121", "412121", "111143", "111341", "131141", "114113", "114311", "411113", "411311",
    "113141", "114131", "311141", "411131", "211412", "211214", "211232", "2331112" };

static void code128(const int *s, int n)
{
    int sum = s[0];
    *widths = 0;
    for (int i = 0; i < n; i++) { strcat(widths, c128[s[i]]); sum += i * s[i]; }
    strcat(widths, c128[sum % 103]);
    strcat(widths, c128[106]);
}
static void code128b(const char *t)
{
    int s[90] = { 104 }, n = 1;
    for (; *t; t++) s[n++] = *t - 32;
    code128(s, n);
}

static sheet bars_sheet(void)                           /* 10 modules of margin at the ends */
{
    int w = 20, x = 10;
    for (char *p = widths; *p; p++) w += *p - '0';
    int h = w * 2 / 5 + 6;
    sheet s = { w, h, malloc((size_t)w * h) };
    memset(s.px, 255, (size_t)w * h);
    for (char *p = widths; *p; p++) {
        if ((p - widths) % 2 == 0)
            for (int y = 3; y < h - 3; y++) memset(s.px + y * w + x, 0, (size_t)(*p - '0'));
        x += *p - '0';
    }
    return s;
}

static sheet qr_sheet(void)
{
    int w = q.size + 8;
    sheet s = { w, w, malloc((size_t)w * w) };
    memset(s.px, 255, (size_t)w * w);
    for (int y = 0; y < q.size; y++)
        for (int x = 0; x < q.size; x++) if (q.m[y * q.size + x]) s.px[(y + 4) * w + x + 4] = 0;
    return s;
}

/* ------------------------------------------------------------------ the camera */

enum { W = 1080, H = 1440 };
static uint8_t photo[W * H];
static code out[8];

static void desk(void)                                  /* a background with something on it */
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            photo[y * W + x] = (uint8_t)(110 + 40 * sinf((float)x / 90) * cosf((float)y / 70) + (x / 160 + y / 200) % 2 * 25);
}

typedef struct { float size, cx, cy, turn, tilt, tilt_way; int mirror; } pose;

/* s as a camera sees it: a plane tilted by `tilt` in the direction tilt_way, turned, size pixels
   per module in the middle */
static void shoot(const sheet *s, pose p)
{
    float ct = cosf(p.turn), st = sinf(p.turn), cw = cosf(p.tilt_way), sw = sinf(p.tilt_way);
    float far = 2.2f * W;                               /* to the sheet, in pixels: a phone's lens, about */
    float reach = p.size * hypotf((float)s->w, (float)s->h);            /* tilted, the near side is larger */
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float sum = 0;
            int in = 0;
            if (fabsf((float)x - p.cx) > reach || fabsf((float)y - p.cy) > reach) continue;
            for (int i = 0; i < 9; i++) {
                float u = (float)x + (float)(i % 3) / 3 + 0.17f - p.cx, v = (float)y + (float)(i / 3) / 3 + 0.17f - p.cy;
                /* along the tilt and across it */
                float a = u * cw + v * sw, b = v * cw - u * sw;
                float depth = 1 / (cosf(p.tilt) - a / far * sinf(p.tilt));
                if (depth < 0 || depth > 8) continue;
                a *= depth;
                b *= depth * cosf(p.tilt);
                u = a * cw - b * sw;
                v = b * cw + a * sw;
                float gx = (u * ct + v * st) / p.size, gy = (v * ct - u * st) / p.size;
                if (p.mirror) gx = -gx;
                gx += (float)s->w / 2;
                gy += (float)s->h / 2;
                if (gx < 0 || gy < 0 || gx >= (float)s->w || gy >= (float)s->h) continue;
                in++;
                sum += s->px[(int)gy * s->w + (int)gx] ? 225 : 35;
            }
            if (in) photo[y * W + x] = (uint8_t)((sum + (float)(photo[y * W + x] * (9 - in))) / 9);
        }
}

/* a box blur of 2 blur + 1 pixels, twice; noise; and the light falls off to the right by `shade` */
static void develop(float blur, float noise, float shade)
{
    static float a[W * H], b[W * H];
    int r = (int)ceilf(blur);
    float edge = blur - (float)(r - 1), all = 1 + 2 * blur;
    for (int i = 0; i < W * H; i++) a[i] = photo[i];
    for (int pass = 0; pass < 4 && r; pass++) {         /* the rim is left as it is */
        int step = pass % 2 ? W : 1, from = r * step, to = W * H - from;
        memcpy(b, a, sizeof b);
        for (int k = 1; k <= r; k++) {
            float part = k == r ? edge : 1;
            for (int i = from; i < to; i++) b[i] += part * (a[i - k * step] + a[i + k * step]);
        }
        for (int i = from; i < to; i++) a[i] = b[i] / all;
    }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float v = a[y * W + x] * (1 - shade * (float)x / W);
            if (noise > 0) v += noise * (unit() + unit() + unit() - 1.5f) * 2;
            photo[y * W + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
}

static double spent, slowest;
static int shots;
static int look(int negative)
{
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int n = codes_find(photo, W, H, negative, out, 8);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    spent += ms;
    if (ms > slowest) slowest = ms;
    shots++;
    return n;
}

static void keep(const char *name)
{
    static uint32_t rgb[W * H];
    char path[600];
    for (int i = 0; i < W * H; i++) rgb[i] = RGB(photo[i], photo[i], photo[i]);
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    if (png_write(path, rgb, W, H, W, 0)) perror(path);
}

/* where the corner x, y of the sheet, in modules from its middle, should be near; far off is a miss */
static int found(int n, int kind, const char *want)
{
    for (int i = 0; i < n; i++) if (out[i].kind == kind && !strcmp(out[i].text, want)) return 1;
    return 0;
}

static float turned(void) { return unit() * 6.2832f; }

/* photos of one kind, which must all be read, and nothing else in them */
static void series(const char *what, int kind, const char *want, sheet s, float size, float tilt, float blur,
                   float noise, float shade)
{
    if (getenv("ONLY") && !strstr(what, getenv("ONLY"))) return;
    int good = 0, wrong = 0, total = PHOTOS;
    for (int i = 0; i < total; i++) {
        desk();
        pose p = { size * (0.9f + 0.2f * unit()), W / 2 + (float)(rnd(80) - 40), H / 2 + (float)(rnd(80) - 40), turned(),
                   tilt * unit(), turned(), 0 };
        shoot(&s, p);
        develop(blur, noise, shade);
        int n = look(0), ok = found(n, kind, want);
        good += ok;
        wrong += n - ok;
        if (!ok) { char name[64]; snprintf(name, sizeof name, "%s-%d", what, i); keep(name); }
    }
    free(s.px);
    if (getenv("SCAN_STATS")) printf("%-22s %2d of %d, %d wrong; %.1f ms each so far\n", what, good, total, wrong, spent / shots);
    fflush(stdout);
    CHECK(good == total && !wrong, "%s: %d of %d photos read, %d wrong", what, good, total, wrong);
}

static sheet make(const char *t)
{
    snprintf(text, sizeof text, "%s", t);
    if (capk_qr_make(&q, text)) exit(1);
    return qr_sheet();
}

static void test_photos(void)
{
    static const char url[] = "https://en.wikipedia.org/wiki/QR_code?x=1234";
    series("qr-easy", CODE_QR, "HELLO", make("HELLO"), 12, 0.3f, 1, 4, 0.2f);
    series("qr-large", CODE_QR, "HELLO", make("HELLO"), 28, 0.3f, 2, 4, 0.2f);
    series("qr-url", CODE_QR, url, make(url), 8, 0.6f, 1, 8, 0.4f);
    series("qr-tilted", CODE_QR, url, make(url), 12, 0.85f, 1, 5, 0.3f);
    series("qr-small", CODE_QR, url, make(url), 3.4f, 0.4f, 0.6f, 5, 0.3f);
    series("qr-blurred", CODE_QR, url, make(url), 6, 0.3f, 1.8f, 5, 0.3f);
    series("qr-noisy", CODE_QR, url, make(url), 8, 0.4f, 1, 16, 0.3f);
    random_text(2, 250);
    { char t[300]; strcpy(t, text); series("qr-250", CODE_QR, t, make(t), 7, 0.5f, 1, 6, 0.3f); }
    random_text(2, 1000);
    { char t[1100]; strcpy(t, text); series("qr-1000", CODE_QR, t, make(t), 6, 0.3f, 0.8f, 5, 0.2f); }
    random_text(2, 2900);
    { static char t[3000]; strcpy(t, text); series("qr-2900", CODE_QR, t, make(t), 3.9f, 0.1f, 0.5f, 4, 0.2f); }

    ean("4006381333931");
    series("ean13", CODE_EAN13, "4006381333931", bars_sheet(), 5, 0.4f, 1, 6, 0.3f);
    ean("4006381333931");
    series("ean13-small", CODE_EAN13, "4006381333931", bars_sheet(), 2.6f, 0.3f, 0.6f, 5, 0.2f);
    ean("9780201379624");
    series("ean13-blurred", CODE_EAN13, "9780201379624", bars_sheet(), 4, 0.3f, 2, 5, 0.3f);
    ean("0036000291452");
    series("upca", CODE_UPCA, "036000291452", bars_sheet(), 5, 0.4f, 1, 6, 0.3f);
    ean("96385074");
    series("ean8", CODE_EAN8, "96385074", bars_sheet(), 6, 0.4f, 1, 6, 0.3f);
    ean("04252614 ");
    series("upce", CODE_UPCE, "04252614", bars_sheet(), 7, 0.4f, 1, 6, 0.3f);
    code128b("Capk-128 \x7e{}");
    series("code128", CODE_128, "Capk-128 ~{}", bars_sheet(), 4, 0.4f, 1, 6, 0.3f);
    /* from set C to B and A, with a shift, and a tab from A */
    static const int mixed[] = { 105, 12, 34, 100, 33, 98, 73, 65, 101, 73, 34 };
    code128(mixed, 11);
    series("code128-sets", CODE_128, "1234A\ta\tB", bars_sheet(), 4, 0.3f, 1, 6, 0.3f);
    code39("CAPK-39 $1.5");
    series("code39", CODE_39, "CAPK-39 $1.5", bars_sheet(), 3.4f, 0.4f, 1, 6, 0.3f);
}

static void test_scenes(void)
{
    /* two QR codes and a barcode, one above the other; each is where it was put */
    for (int i = 0; i < 4; i++) {
        desk();
        sheet a = make("the first"), b;
        shoot(&a, (pose){ 9, 380, 300, turned(), 0.3f * unit(), turned(), 0 });
        b = make("https://example.com/the/second");
        shoot(&b, (pose){ 9, 640, 720, turned(), 0.3f * unit(), turned(), 0 });
        ean("4006381333931");
        sheet c = bars_sheet();
        shoot(&c, (pose){ 4, 500, 1150, 0.5f * unit(), 0.3f * unit(), turned(), 0 });
        free(a.px); free(b.px); free(c.px);
        develop(1, 5, 0.3f);
        int n = look(0), ok = n == 3 && found(n, CODE_QR, "the first") && found(n, CODE_QR, "https://example.com/the/second")
                              && found(n, CODE_EAN13, "4006381333931");
        CHECK(ok, "three codes in a photo: %d found", n);
        if (!ok) keep("three");
        for (int k = 0; ok && k < n; k++) {
            float x = 0, y = 0, cy = out[k].kind == CODE_EAN13 ? 1150 : strlen(out[k].text) < 10 ? 300 : 720;
            float cx = out[k].kind == CODE_EAN13 ? 500 : strlen(out[k].text) < 10 ? 380 : 640;
            for (int j = 0; j < 4; j++) { x += out[k].at[j].x / 4; y += out[k].at[j].y / 4; }
            CHECK(hypotf(x - cx, y - cy) < 40, "%s is at %.0f, %.0f, not %.0f, %.0f", out[k].text, (double)x, (double)y,
                  (double)cx, (double)cy);
        }
    }
    /* light on dark: only when asked for; in a mirror, or from behind; a code that fills the picture */
    sheet s = make("inside out");
    desk();
    shoot(&s, (pose){ 10, W / 2, H / 2, 0.3f, 0.2f, 1, 0 });
    for (int i = 0; i < W * H; i++) photo[i] = 255 - photo[i];
    develop(1, 5, 0);
    int n = look(0);
    CHECK(n == 0, "light on dark, and %d found as dark on light", n);
    CHECK(found(look(1), CODE_QR, "inside out"), "light on dark: not read");
    desk();
    shoot(&s, (pose){ 10, W / 2, H / 2, 0.3f, 0.2f, 1, 1 });
    develop(1, 5, 0);
    CHECK(found(look(0), CODE_QR, "inside out"), "mirrored: not read");
    memset(photo, 235, sizeof photo);
    shoot(&s, (pose){ 46, W / 2, H / 2, 0, 0, 0, 0 });
    develop(2, 5, 0.3f);
    CHECK(found(look(0), CODE_QR, "inside out"), "46 pixels a module: not read");
    free(s.px);

    /* no code: the desk, stripes, text-like blocks, noise; and sizes that leave no room for one */
    for (int i = 0; i < 12; i++) {
        desk();
        int step = 3 + rnd(12);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint8_t *p = &photo[y * W + x];
                if (i % 4 == 1) *p = x / step % 2 ? 40 : 220;
                if (i % 4 == 2 && y / step % 3) *p = ((x / step * 7919 + y / step / 3 * 104729) ^ (x / step * x / step)) % 5 < 2 ? 40 : 220;
                if (i % 4 == 3) *p = (uint8_t)rnd(256);
            }
        develop(i % 4 == 3 ? 0 : 0.5f, i % 4 ? 5 : 20, 0.3f);
        n = look(i & 1);
        CHECK(n == 0, "%d codes in picture %d of nothing: %s", n, i, n ? out[0].text : "");
        if (n) keep("nothing");
    }
    for (int w = 1; w < 40; w += 3)
        for (int h = 1; h < 40; h += 5) CHECK(!codes_find(photo, w, h, w & 1, out, 8), "a code in %d x %d pixels", w, h);
}

int main(int argc, char **argv)
{
    dir = argc > 1 ? argv[1] : ".";
    test_known();
    test_read();
    test_photos();
    test_scenes();
    if (fails) { printf("scan: %d of %d checks failed\n", fails, checks); return 1; }
    printf("ok   scan: all %d checks passed\n", checks);
    return 0;
}
