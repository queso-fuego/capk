/* Host-side test of runtime/gfx.c under ASan/UBSan: every primitive, drawn
 * fully or partly off-canvas, must stay inside the canvas (guard rows/columns
 * around it must stay untouched) and pixel results must match expectations. */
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
static int fails;

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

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

    if (fails) { printf("%d gfx check(s) failed\n", fails); return 1; }
    printf("gfx: all checks passed\n");
    return 0;
}
