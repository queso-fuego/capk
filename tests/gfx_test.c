/* Host-side test of runtime/gfx.c under ASan/UBSan: every primitive, drawn
 * fully or partly off-canvas, must stay inside the canvas (guard rows/columns
 * around it must stay untouched) and pixel results must match expectations. */
#define TEST "gfx"
#include "check.h"
#include "capk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 64
#define H 48
#define PAD 8                      /* guard border, in pixels */
#define STRIDE (W + 2 * PAD)
#define GUARD 0xdeadbeefu
static uint32_t mem[(H + 2 * PAD) * STRIDE];
static capk_canvas cv = { mem + PAD * STRIDE + PAD, W, H, STRIDE };

static void reset(void)
{
    for (size_t i = 0; i < sizeof mem / sizeof *mem; i++) mem[i] = GUARD;
    capk_clear(&cv, 0);
}
static uint32_t px(int x, int y) { return cv.px[y * STRIDE + x]; }
static int guards_intact(void)
{
    for (int y = 0; y < H + 2 * PAD; y++)
        for (int x = 0; x < STRIDE; x++) {
            int in = y >= PAD && y < PAD + H && x >= PAD && x < PAD + W;
            if (!in && mem[y * STRIDE + x] != GUARD) return 0;
        }
    return 1;
}
static int count(uint32_t c)
{
    int n = 0;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) n += px(x, y) == c;
    return n;
}

int main(void)
{
    const uint32_t R = RGB(255, 0, 0);

    reset();
    CHECK(count(0) == W * H, "clear");
    CHECK(guards_intact(), "clear touched guard");

    reset(); capk_rect(&cv, 10, 5, 4, 3, R);
    CHECK(count(R) == 12 && px(10, 5) == R && px(13, 7) == R && px(14, 7) == 0, "rect exact");

    /* off-canvas and degenerate shapes: must clip, never write outside */
    static const int rects[][4] = { {-10, -10, 20, 20}, {W - 3, H - 3, 50, 50}, {-100, 0, 50, 5},
                                    {0, -100, 5, 50}, {5, 5, -3, 4}, {5, 5, 4, -3}, {W, H, 5, 5} };
    for (size_t i = 0; i < sizeof rects / sizeof *rects; i++) {
        reset(); capk_rect(&cv, rects[i][0], rects[i][1], rects[i][2], rects[i][3], R);
        CHECK(guards_intact(), "rect %zu wrote outside canvas", i);
    }
    reset(); capk_rect(&cv, -10, -10, 20, 20, R);
    CHECK(count(R) == 100, "clipped rect area %d", count(R));

    static const int circles[][3] = { {0, 0, 10}, {W, H, 10}, {-5, H / 2, 12}, {W / 2, -20, 25},
                                      {W / 2, H / 2, 200}, {W / 2, H / 2, 0}, {-50, -50, 3} };
    for (size_t i = 0; i < sizeof circles / sizeof *circles; i++) {
        reset(); capk_circle(&cv, circles[i][0], circles[i][1], circles[i][2], R);
        CHECK(guards_intact(), "circle %zu wrote outside canvas", i);
    }
    reset(); capk_circle(&cv, W / 2, H / 2, 200, R);
    CHECK(count(R) == W * H, "huge circle should fill canvas");
    reset(); capk_circle(&cv, 20, 20, 5, R);
    CHECK(px(20, 20) == R && px(25, 20) == R && px(26, 20) == 0 && px(24, 24) == 0, "circle shape");

    static const int lines[][5] = { {-20, -20, W + 20, H + 20, 1}, {-20, -20, W + 20, H + 20, 9},
                                    {0, 0, W - 1, 0, 6}, {W - 1, H - 1, W - 1, H - 1, 1},
                                    {-5, 10, -5, 30, 1}, {10, 10, 50, 10, 1} };
    for (size_t i = 0; i < sizeof lines / sizeof *lines; i++) {
        reset();
        capk_line(&cv, lines[i][0], lines[i][1], lines[i][2], lines[i][3], lines[i][4], R);
        CHECK(guards_intact(), "line %zu wrote outside canvas", i);
    }
    reset(); capk_line(&cv, 10, 10, 50, 10, 1, R);
    CHECK(count(R) == 41, "1px horizontal line length %d", count(R));

    /* text: width formula, glyph pixels, clipping at the edges, non-ASCII bytes */
    CHECK(capk_text_width(1, "") == 0 && capk_text_width(1, "A") == 5 && capk_text_width(2, "AB") == 22,
          "text width");
    reset();
    int w = capk_text(&cv, 1, 1, 1, R, "I");
    CHECK(w == 6 && px(2, 1) == R && px(3, 1) == R && px(4, 1) == R && px(1, 1) == 0 && px(3, 4) == R,
          "glyph I");
    reset(); capk_text(&cv, W - 8, H - 4, 3, R, "WIDE TEXT \xff\x80 hi");
    CHECK(guards_intact(), "text wrote outside canvas");
    reset(); capk_text(&cv, -30, -10, 4, R, "CLIP");
    CHECK(guards_intact(), "negative-origin text wrote outside canvas");
    reset(); capk_text(&cv, 0, 0, 1, R, "a"); int lower = count(R);
    reset(); capk_text(&cv, 0, 0, 1, R, "A");
    CHECK(lower == count(R) && lower > 0, "lowercase maps to uppercase");

    /* UTF-8: one cell per code point; bad bytes are one U+FFFD each */
    CHECK(capk_text_width(1, "caf\xc3\xa9") == 23 && capk_text_width(1, "\xf0\x9f\x98\x80") == 5,
          "UTF-8 width");
    CHECK(capk_text_width(1, "\xff\x80") == 11 && capk_text_width(1, "\xe2\x82") == 5,
          "malformed UTF-8 width");
    const char *u = "\xc3\xa9\xed\xa0\x80\xc0\xaf!";       /* é, a surrogate, an overlong '/' */
    unsigned u1 = capk_utf8_next(&u), u2 = capk_utf8_next(&u), u3 = capk_utf8_next(&u);
    CHECK(u1 == 0xe9 && u2 == 0xfffd && u3 == 0xfffd, "decode %x %x %x", u1, u2, u3);
    for (unsigned cp = 1; cp <= 0x10ffff; cp++) {
        char d[5] = { 0 };
        if (cp >= 0xd800 && cp < 0xe000) continue;
        int n = capk_utf8_put(d, cp);
        u = d;
        if (capk_utf8_next(&u) != cp || u != d + n || capk_utf8_start(d, (size_t)n - 1) != 0)
            CHECK(0, "U+%04X does not come back from UTF-8", cp);
    }
    CHECK(capk_utf8_start("a\xc3\xa9" "b", 2) == 1 && capk_utf8_start("a\xc3\xa9" "b", 3) == 3 && capk_utf8_start("", 0) == 0,
          "where a character starts");
    char sp[8] = "wrld";
    CHECK(capk_splice(sp, sizeof sp, 1, 1, "o") == 5 && !strcmp(sp, "world"), "splice: insert");
    CHECK(capk_splice(sp, sizeof sp, 0, 3, "bo") == 4 && !strcmp(sp, "bold"), "splice: replace");
    CHECK(capk_splice(sp, sizeof sp, 4, 4, "est") == 7 && !strcmp(sp, "boldest"), "splice: to the last byte");
    CHECK(capk_splice(sp, sizeof sp, 7, 7, "!") == -1 && !strcmp(sp, "boldest"), "splice: too long");
    CHECK(capk_splice(sp, sizeof sp, 0, 7, "") == 0 && !*sp, "splice: all of it deleted");
    reset(); capk_text(&cv, 0, 0, 1, R, "\xc3\xa9"); int box = count(R);
    CHECK(box == 20, "a character outside the font draws a hollow box (%d px)", box);
    reset(); capk_text(&cv, W - 3, H - 3, 2, R, "\xf0\x9f\x98\x80\xc3");
    CHECK(guards_intact(), "UTF-8 text wrote outside canvas");

    /* UI: dp, cells, inside, wrapped text */
    capk_app a = { 0 };
    a.dpi = 420;
    CHECK(capk_dp(&a, 48) == 126 && capk_dp(&a, 0.1f) == 1 && capk_dp(&a, 0) == 0, "capk_dp");
    capk_box row = { 10, 5, 101, 20 };
    int sum = 0, prev_end = row.x;
    for (int i = 0; i < 3; i++) {
        capk_box b = capk_cell(row, i, 3, 4);
        CHECK(b.x == prev_end + (i ? 4 : 0) && b.y == 5 && b.h == 20, "cell %d at %d", i, b.x);
        sum += b.w; prev_end = b.x + b.w;
    }
    CHECK(prev_end == row.x + row.w && sum == row.w - 8, "cells fill the row (%d, %d)", prev_end, sum);
    capk_box in = { 2, 3, 4, 5 };
    CHECK(capk_inside(in, 2, 3) && capk_inside(in, 5.9f, 7.9f) && !capk_inside(in, 6, 3)
          && !capk_inside(in, 2, 8) && !capk_inside(in, 1.9f, 4), "capk_inside");
    capk_box tb = { 0, 0, 6 * 5 - 1, 40 };                /* 5 cells wide, 4 lines of 10 */
    int cx, cy;
    const char *rest = capk_text_wrap(NULL, tb, 1, R, "AB CD EF", &cx, &cy);
    CHECK(!*rest && cx == 12 && cy == 10, "wrap at a space: cursor %d,%d", cx, cy);
    rest = capk_text_wrap(NULL, tb, 1, R, "ABCDEFGH", &cx, &cy);
    CHECK(!*rest && cx == 18 && cy == 10, "a long word breaks: cursor %d,%d", cx, cy);
    rest = capk_text_wrap(NULL, tb, 1, R, "A\nB\nC\nD\nE", &cx, &cy);
    CHECK(*rest == 'E' && cy == 40, "stops at the bottom: rest \"%s\", y %d", rest, cy);
    rest = capk_text_wrap(NULL, tb, 1, R, "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", &cx, &cy);
    CHECK(!*rest && cx == 6 && cy == 10, "UTF-8 wraps by character: cursor %d,%d", cx, cy);
    reset(); capk_box off = { W - 10, H - 12, 40, 40 };
    capk_text_wrap(&cv, off, 2, R, "WRAPPED TEXT RUNS OFF THE CANVAS \xf0\x9f\x98\x80", NULL, NULL);
    capk_button(&cv, off, 3, R, 0, "BUTTON");
    CHECK(guards_intact(), "wrapped text or button wrote outside canvas");

    /* images: an exact copy at their own size, blending by premultiplied alpha, bilinear
       scaling, and clipping */
    static uint32_t ipx[4 * 3];
    capk_canvas img = { ipx, 4, 3, 4 };
    for (int i = 0; i < 12; i++) ipx[i] = RGB(i * 20, 255 - i * 20, i);
    reset(); capk_image_draw(&cv, &img, 10, 5, 4, 3);
    int same = 1;
    for (int i = 0; i < 12; i++) same &= px(10 + i % 4, 5 + i / 4) == ipx[i];
    CHECK(same && px(9, 5) == 0 && px(14, 5) == 0 && px(10, 8) == 0, "image copied 1:1");
    capk_clear(&img, 0x80000080u);                       /* red at half alpha, premultiplied */
    reset(); capk_clear(&cv, RGB(255, 255, 255)); capk_image_draw(&cv, &img, 0, 0, 4, 3);
    uint32_t p = px(1, 1);
    CHECK((p & 0xff) >= 254 && (p >> 8 & 0xff) >= 126 && (p >> 8 & 0xff) <= 128
          && (p >> 16 & 0xff) == (p >> 8 & 0xff) && p >> 24 == 255, "half red over white: %08x", (unsigned)p);
    capk_clear(&img, 0);
    capk_image_draw(&cv, &img, 0, 0, 4, 3);
    CHECK(px(1, 1) == p, "a clear image leaves the canvas alone");
    capk_canvas two = { ipx, 2, 1, 2 };
    ipx[0] = RGB(0, 0, 0); ipx[1] = RGB(255, 255, 255);
    reset(); capk_image_draw(&cv, &two, 0, 0, 4, 1);
    CHECK((px(0, 0) & 0xff) == 0 && (px(1, 0) & 0xff) == 63 && (px(2, 0) & 0xff) == 191
          && (px(3, 0) & 0xff) == 255, "2x wider, bilinear: %d %d %d %d", (int)(px(0, 0) & 0xff),
          (int)(px(1, 0) & 0xff), (int)(px(2, 0) & 0xff), (int)(px(3, 0) & 0xff));
    capk_clear(&img, RGB(10, 200, 30));
    reset(); capk_image_draw(&cv, &img, 3, 3, 2, 7);
    CHECK(count(RGB(10, 200, 30)) == 14, "one color stays exact when scaled");
    reset(); capk_image_draw(&cv, &img, -5000, -7000, 10000, 14000);
    CHECK(count(RGB(10, 200, 30)) == W * H && guards_intact(), "zoomed far in: fills, clipped");
    static const int boxes[][4] = { {-3, -2, 4, 3}, {W - 2, H - 1, 4, 3}, {-50, 0, 40, 9},
                                    {W, H, 4, 3}, {5, 5, 0, 3}, {5, 5, 4, -3}, {-9, -9, W * 3, 2} };
    for (size_t i = 0; i < sizeof boxes / sizeof *boxes; i++) {
        reset(); capk_image_draw(&cv, &img, boxes[i][0], boxes[i][1], boxes[i][2], boxes[i][3]);
        CHECK(guards_intact(), "image %zu wrote outside canvas", i);
    }

    /* camera frames: YUV 4:2:0 to RGB, turned and mirrored. Y numbers each pixel (gray, as U
       and V are 128); the rows have padding, and U and V come planar and interleaved. */
    enum { FW = 6, FH = 4, YS = 9, CS = 8 };
    uint8_t ys[FH * YS], uvs[FH / 2 * CS * 2];
    for (int y = 0; y < FH; y++)
        for (int x = 0; x < FW; x++) ys[y * YS + x] = (uint8_t)(10 + x + 20 * y);
    memset(uvs, 128, sizeof uvs);
    for (int il = 0; il < 2; il++)
        for (int turn = 0; turn < 360; turn += 90)
            for (int mirror = 0; mirror < 2; mirror++) {
                capk__yuv f = { ys, uvs, uvs + (il ? 1 : FH / 2 * CS), FW, FH, YS, CS, il ? 2 : 1 };
                capk_canvas out = { malloc(FW * FH * sizeof(uint32_t)), 0, 0, 0 };
                capk__yuv_to_canvas(&f, turn, mirror, &out);
                int side = turn % 180 != 0, bad = 0;
                CHECK(out.w == (side ? FH : FW) && out.h == (side ? FW : FH) && out.stride == out.w,
                      "turned %d: %dx%d", turn, out.w, out.h);
                for (int dy = 0; dy < out.h; dy++)
                    for (int dx = 0; dx < out.w; dx++) {
                        int ux = mirror ? out.w - 1 - dx : dx, sx, sy;   /* back to the frame */
                        if (turn == 90) { sx = dy; sy = FH - 1 - ux; }
                        else if (turn == 180) { sx = FW - 1 - ux; sy = FH - 1 - dy; }
                        else if (turn == 270) { sx = FW - 1 - dy; sy = ux; }
                        else { sx = ux; sy = dy; }
                        int g = 10 + sx + 20 * sy;
                        bad += out.px[dy * out.stride + dx] != RGB(g, g, g);
                    }
                CHECK(!bad, "frame turned %d, mirror %d, interleaved %d: %d pixels wrong", turn,
                      mirror, il, bad);
                free(out.px);
            }
    /* colors: BT.601 full range, clamped */
    static const struct { uint8_t y, u, v, r, g, b; } col[] = {
        { 76, 85, 255, 255, 0, 0 }, { 150, 44, 21, 0, 255, 0 }, { 29, 255, 107, 0, 0, 255 },
        { 255, 128, 128, 255, 255, 255 }, { 0, 128, 128, 0, 0, 0 }, { 0, 255, 255, 178, 0, 225 },
    };
    for (size_t i = 0; i < sizeof col / sizeof *col; i++) {
        uint8_t y4[4] = { col[i].y, col[i].y, col[i].y, col[i].y };
        capk__yuv f = { y4, &col[i].u, &col[i].v, 2, 2, 2, 1, 1 };
        uint32_t o[4];
        capk_canvas out = { o, 0, 0, 0 };
        capk__yuv_to_canvas(&f, 0, 0, &out);
        int r = o[3] & 0xff, g = o[3] >> 8 & 0xff, b = o[3] >> 16 & 0xff;
        CHECK(abs(r - col[i].r) <= 2 && abs(g - col[i].g) <= 2 && abs(b - col[i].b) <= 2
              && o[3] >> 24 == 0xff, "YUV %d %d %d: RGB %d %d %d", col[i].y, col[i].u, col[i].v,
              r, g, b);
    }

    if (fails) { printf("%d gfx check(s) failed\n", fails); return 1; }
    printf("gfx: all checks passed\n");
    return 0;
}
