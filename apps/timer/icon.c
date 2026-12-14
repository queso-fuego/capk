/* timer's launcher icon (drawn at build time, see app_icon in capk.h): a stopwatch, its hand
 * at a quarter past */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, cx = w / 2, cy = w * 54 / 100, r = w * 22 / 100, t = w / 40;
    capk_clear(c, RGB(200, 80, 40));
    capk_rect(c, cx - w / 30, cy - r - w / 11, w / 15, w / 14, RGB(246, 244, 238));   /* crown */
    capk_circle(c, cx, cy, r + t, RGB(246, 244, 238));
    capk_circle(c, cx, cy, r - t, RGB(30, 32, 40));
    capk_line(c, cx, cy, cx, cy - r * 3 / 4, t, RGB(246, 244, 238));
    capk_line(c, cx, cy, cx + r / 2, cy, t, RGB(246, 244, 238));
    capk_circle(c, cx, cy, t, RGB(200, 80, 40));
}
