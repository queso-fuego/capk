/* tuner's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a meter's scale on a dark face, its needle straight up and green: in tune */
#include "capk.h"
#include <math.h>

static void draw(capk_canvas *c, uint32_t bg, uint32_t tick, uint32_t mid, uint32_t needle)
{
    int w = c->w, cx = w / 2, cy = w * 62 / 100, r = w * 26 / 100;
    capk_clear(c, bg);
    for (int k = -5; k <= 5; k++) {                   /* ticks every 10 cents, on an arc */
        float a = (float)k * 0.22f;
        int in = k == 0 ? r * 70 / 100 : k % 5 ? r * 86 / 100 : r * 76 / 100;
        capk_line(c, cx + (int)(sinf(a) * (float)in), cy - (int)(cosf(a) * (float)in),
                  cx + (int)(sinf(a) * (float)r), cy - (int)(cosf(a) * (float)r),
                  w / 90 + 1, k ? tick : mid);
    }
    capk_line(c, cx, cy, cx, cy - r * 92 / 100, w / 36, needle);   /* the needle */
    capk_circle(c, cx, cy, w / 22, needle);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(18, 24, 34), RGB(110, 125, 145), RGB(230, 236, 242), RGB(70, 210, 130));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255));
}
