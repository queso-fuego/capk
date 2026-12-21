/* recorder's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): a
 * microphone, between the waves of what it hears */
#include "capk.h"

static void pill(capk_canvas *c, int x, int y0, int y1, int r, uint32_t color)     /* upright, round at its ends */
{
    capk_circle(c, x, y0 + r, r, color);
    capk_circle(c, x, y1 - r, r, color);
    capk_rect(c, x - r, y0 + r, 2 * r + 1, y1 - y0 - 2 * r, color);
}

static void draw(capk_canvas *c, uint32_t mic, uint32_t stand, uint32_t wave, uint32_t hole)
{
    int w = c->w, x = w / 2, r = w * 7 / 100, t = w * 2 / 100;
    /* the bow under it: a ring's lower half, and the foot */
    int by = w * 49 / 100, br = w * 12 / 100;
    capk_circle(c, x, by, br, stand);
    capk_circle(c, x, by, br - 2 * t, hole);
    capk_rect(c, x - br - 1, by - br - 1, 2 * br + 3, br + 1, hole);
    capk_rect(c, x - t, by + br - t, 2 * t, w * 7 / 100, stand);
    pill(c, x, w * 31 / 100, w * 55 / 100, r, mic);
    static const int half[] = { 7, 11, 5 };              /* of the waves, from the middle out, in hundredths */
    for (int i = 0; i < 3; i++)
        for (int side = -1; side <= 1; side += 2) {
            int wx = x + side * w * (17 + 5 * i) / 100;
            pill(c, wx, w * (47 - half[i]) / 100, w * (47 + half[i]) / 100, w * 14 / 1000, wave);
        }
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(46, 30, 52));
    draw(c, RGB(240, 84, 76), RGB(238, 226, 232), RGB(250, 178, 110), RGB(46, 30, 52));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255), RGB(0, 0, 0));
}
