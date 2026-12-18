/* share's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a phone, and an arrow each way beside it */
#include "capk.h"

static void arrow(capk_canvas *c, int x, int from, int to, uint32_t color)
{
    int th = c->w / 24, side = c->w / 20, d = to > from ? -side : side;
    capk_line(c, x, from, x, to, th, color);
    capk_line(c, x - side, to + d, x, to, th, color);
    capk_line(c, x + side, to + d, x, to, th, color);
}

static void draw(capk_canvas *c, uint32_t bg, uint32_t phone, uint32_t screen, uint32_t up, uint32_t down)
{
    int w = c->w;
    capk_clear(c, bg);
    capk_rect(c, w * 27 / 100, w * 31 / 100, w * 20 / 100, w * 38 / 100, phone);
    capk_rect(c, w * 295 / 1000, w * 35 / 100, w * 15 / 100, w * 28 / 100, screen);
    arrow(c, w * 56 / 100, w * 61 / 100, w * 39 / 100, up);
    arrow(c, w * 70 / 100, w * 39 / 100, w * 61 / 100, down);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(31, 122, 77), RGB(24, 34, 30), RGB(214, 240, 224), RGB(255, 206, 84), RGB(255, 255, 255));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255));
}
