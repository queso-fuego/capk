/* paint's launcher icon (drawn at build time, see app_icon in capk.h): three brush strokes */
#include "capk.h"
#include <math.h>

static void stroke(capk_canvas *c, float y, float amp, float phase, uint32_t color)
{
    int w = c->w, px = 0, py = 0;
    for (int i = 0; i <= 40; i++) {
        float t = i / 40.0f, x = 0.27f + 0.46f * t;
        int ix = (int)(x * w), iy = (int)((y + amp * sinf(6.2832f * t + phase)) * w);
        if (i) capk_line(c, px, py, ix, iy, w / 16, color);
        px = ix; py = iy;
    }
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(236, 238, 242));
    stroke(c, 0.39f, 0.04f, 0.0f, RGB(220, 50, 50));
    stroke(c, 0.50f, 0.04f, 1.2f, RGB(40, 110, 220));
    stroke(c, 0.61f, 0.04f, 2.4f, RGB(240, 180, 30));
}
