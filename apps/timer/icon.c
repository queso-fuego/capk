/* timer's launcher icon and its themed version (drawn at build time, see app_icon in
 * capk.h): a stopwatch, its hand at a quarter past */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t metal, uint32_t face)
{
    int w = c->w, cx = w / 2, cy = w * 54 / 100, r = w * 22 / 100, t = w / 40;
    capk_clear(c, bg);
    capk_rect(c, cx - w / 30, cy - r - w / 11, w / 15, w / 14, metal);   /* crown */
    capk_circle(c, cx, cy, r + t, metal);
    capk_circle(c, cx, cy, r - t, face);
    capk_line(c, cx, cy, cx, cy - r * 3 / 4, t, metal);
    capk_line(c, cx, cy, cx + r / 2, cy, t, metal);
    capk_circle(c, cx, cy, t, bg);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(200, 80, 40), RGB(246, 244, 238), RGB(30, 32, 40));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0));
}
