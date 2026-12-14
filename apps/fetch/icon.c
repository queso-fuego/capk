/* fetch's launcher icon (drawn at build time, see app_icon in capk.h): a page coming down */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, x0 = w * 35 / 100, y0 = w * 42 / 100, pw = w * 30 / 100, ph = w * 30 / 100;
    capk_clear(c, RGB(50, 90, 170));
    capk_rect(c, x0, y0, pw, ph, RGB(245, 247, 250));
    for (int i = 0; i < 3; i++)
        capk_rect(c, x0 + pw / 6, y0 + ph / 5 + i * ph / 4, pw * (i == 2 ? 2 : 4) / 6, w / 40,
                  RGB(120, 140, 170));
    int ax = w / 2, th = w / 22;                        /* the arrow above the page */
    capk_line(c, ax, w * 20 / 100, ax, w * 36 / 100, th, RGB(255, 200, 60));
    capk_line(c, ax - w / 14, w * 30 / 100, ax, w * 37 / 100, th, RGB(255, 200, 60));
    capk_line(c, ax + w / 14, w * 30 / 100, ax, w * 37 / 100, th, RGB(255, 200, 60));
}
