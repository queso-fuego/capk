/* notes' launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a sheet with a list on it, two of its three boxes ticked */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t sheet, uint32_t text, uint32_t tick)
{
    int w = c->w, x0 = w * 31 / 100, y0 = w * 28 / 100, sw = w * 38 / 100, sh = w * 44 / 100;
    capk_clear(c, bg);
    capk_rect(c, x0, y0, sw, sh, sheet);
    int b = w * 7 / 100, t = w / 72;                   /* a box, and how thick its edge is */
    for (int i = 0; i < 3; i++) {
        int x = x0 + sw / 9, y = y0 + sh / 9 + i * sh * 29 / 100;
        capk_rect(c, x, y, b, b, text);
        capk_rect(c, x + t, y + t, b - 2 * t, b - 2 * t, sheet);
        if (i < 2) {
            capk_line(c, x + b / 4, y + b / 2, x + b / 2, y + b * 3 / 4, w / 50, tick);
            capk_line(c, x + b / 2, y + b * 3 / 4, x + b * 9 / 8, y - b / 8, w / 50, tick);
        }
        capk_rect(c, x + b * 3 / 2, y + (b - w / 36) / 2, sw * (i == 1 ? 38 : 50) / 100, w / 36, text);
    }
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(240, 180, 50), RGB(255, 252, 240), RGB(96, 92, 84), RGB(40, 140, 90));
}

void app_icon_mono(capk_canvas *c)          /* a white sheet, the list cut out */
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(0, 0, 0));
}
