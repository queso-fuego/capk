/* fetch's launcher icon and its themed version (drawn at build time, see app_icon in
 * capk.h): a page coming down */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t page, uint32_t text, uint32_t arrow)
{
    int w = c->w, x0 = w * 35 / 100, y0 = w * 42 / 100, pw = w * 30 / 100, ph = w * 30 / 100;
    capk_clear(c, bg);
    capk_rect(c, x0, y0, pw, ph, page);
    for (int i = 0; i < 3; i++)
        capk_rect(c, x0 + pw / 6, y0 + ph / 5 + i * ph / 4, pw * (i == 2 ? 2 : 4) / 6, w / 40, text);
    int ax = w / 2, th = w / 22;                        /* the arrow above the page */
    capk_line(c, ax, w * 20 / 100, ax, w * 36 / 100, th, arrow);
    capk_line(c, ax - w / 14, w * 30 / 100, ax, w * 37 / 100, th, arrow);
    capk_line(c, ax + w / 14, w * 30 / 100, ax, w * 37 / 100, th, arrow);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(50, 90, 170), RGB(245, 247, 250), RGB(120, 140, 170), RGB(255, 200, 60));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(255, 255, 255));
}
