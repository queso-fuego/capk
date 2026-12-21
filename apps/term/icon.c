/* term's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): a prompt */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t mark, uint32_t cursor)
{
    int w = c->w, t = w * 45 / 1000, x = w * 34 / 100, y = w * 40 / 100, s = w * 11 / 100;
    capk_line(c, x, y, x + s, y + s, t, mark);
    capk_line(c, x + s, y + s, x, y + 2 * s, t, mark);
    capk_rect(c, w * 51 / 100, y + 2 * s - t / 2, w * 16 / 100, t, cursor);
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(24, 30, 36));
    draw(c, RGB(127, 216, 164), RGB(232, 236, 240));
}

void app_icon_mono(capk_canvas *c) { draw(c, RGB(255, 255, 255), RGB(255, 255, 255)); }
