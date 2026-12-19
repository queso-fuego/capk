/* track's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): a way that
 * winds up to a pin */
#include "capk.h"
#include <math.h>

/* a pin whose point is at x, y: a disc, and the two sides that meet there */
static void pin(capk_canvas *c, float x, float y, float r, uint32_t color, uint32_t hole)
{
    float top = y - 2.5f * r;
    capk_circle(c, (int)x, (int)top, (int)r, color);
    /* the sides leave the disc where they touch it: 0.4 of r below its middle */
    for (int i = (int)(top + 0.4f * r); i <= (int)y; i++) {
        int half = (int)(0.917f * r * (y - (float)i) / (y - top - 0.4f * r));
        capk_rect(c, (int)x - half, i, 2 * half + 1, 1, color);
    }
    capk_circle(c, (int)x, (int)top, (int)(r * 0.42f), hole);
}

static void draw(capk_canvas *c, uint32_t way, uint32_t start, uint32_t color, uint32_t hole)
{
    float w = (float)c->w;
    float x0 = w * 0.33f, y0 = w * 0.665f, x1 = w * 0.60f, y1 = w * 0.61f;
    for (int i = 0; i <= 400; i++) {
        float t = (float)i / 400;
        float x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t + w * 0.06f * sinf(t * 6.2831853f);
        capk_circle(c, (int)x, (int)y, (int)(w * 0.020f), way);
    }
    capk_circle(c, (int)x0, (int)y0, (int)(w * 0.042f), start);
    pin(c, x1, y1, w * 0.095f, color, hole);
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(222, 234, 214));
    /* fields */
    capk_rect(c, 0, 0, c->w * 45 / 100, c->h * 42 / 100, RGB(196, 220, 184));
    capk_rect(c, c->w * 56 / 100, c->h * 70 / 100, c->w, c->h, RGB(176, 212, 232));
    draw(c, RGB(36, 108, 196), RGB(36, 108, 196), RGB(214, 52, 46), RGB(255, 255, 255));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255), RGB(0, 0, 0));
}
