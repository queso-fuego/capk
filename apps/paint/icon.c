/* paint's launcher icon and its themed version (drawn at build time, see app_icon in
 * capk.h): three brush strokes */
#include "capk.h"
#include <math.h>

static void stroke(capk_canvas *c, float y, float amp, float phase, int width, uint32_t color)
{
    int w = c->w, px = 0, py = 0;
    for (int i = 0; i <= 40; i++) {
        float t = i / 40.0f, x = 0.27f + 0.46f * t;
        int ix = (int)(x * w), iy = (int)((y + amp * sinf(6.2832f * t + phase)) * w);
        if (i) capk_line(c, px, py, ix, iy, width, color);
        px = ix; py = iy;
    }
}

static const float strokes[3][2] = { { 0.39f, 0.0f }, { 0.50f, 1.2f }, { 0.61f, 2.4f } };

void app_icon(capk_canvas *c)
{
    static const uint32_t ink[3] = { RGB(220, 50, 50), RGB(40, 110, 220), RGB(240, 180, 30) };
    capk_clear(c, RGB(236, 238, 242));
    for (int i = 0; i < 3; i++) stroke(c, strokes[i][0], 0.04f, strokes[i][1], c->w / 16, ink[i]);
}

/* white strokes, each cut out of the one before it by a black rim */
void app_icon_mono(capk_canvas *c)
{
    for (int i = 0; i < 3; i++) {
        stroke(c, strokes[i][0], 0.04f, strokes[i][1], c->w / 16 + c->w / 30, RGB(0, 0, 0));
        stroke(c, strokes[i][0], 0.04f, strokes[i][1], c->w / 16, RGB(255, 255, 255));
    }
}
