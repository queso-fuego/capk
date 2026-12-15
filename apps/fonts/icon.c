/* fonts' launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a capital A and a small a, in round strokes */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t ink, uint32_t hole)
{
    int w = c->w, t = w * 7 / 100;                       /* stroke width */
    int top = w * 33 / 100, bot = w * 66 / 100;
    capk_clear(c, bg);
    /* A: two legs from the apex, and the bar */
    int ax = w * 38 / 100, al = w * 25 / 100, ar = w * 51 / 100;
    capk_line(c, ax, top, al, bot, t, ink);
    capk_line(c, ax, top, ar, bot, t, ink);
    capk_line(c, al + (ax - al) * 4 / 10, bot - (bot - top) * 4 / 10,
              ar - (ar - ax) * 4 / 10, bot - (bot - top) * 4 / 10, t * 8 / 10, ink);
    /* a: a ring and a stem on its right */
    int r = w * 9 / 100, cx = w * 64 / 100, cy = bot - r + t / 4;
    capk_circle(c, cx, cy, r + t / 2, ink);
    capk_circle(c, cx, cy, r - t / 2, hole);
    capk_line(c, cx + r, cy - r, cx + r, bot, t, ink);
}

void app_icon(capk_canvas *c) { draw(c, RGB(150, 44, 64), RGB(252, 238, 214), RGB(150, 44, 64)); }

void app_icon_mono(capk_canvas *c) { draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0)); }
