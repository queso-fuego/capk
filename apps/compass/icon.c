/* compass' launcher icon and its themed version (drawn at build time, see app_icon in capk.h): a
 * needle in a round case, a little off north */
#include "capk.h"
#include <math.h>

/* the needle's two halves, n pixels to its point, row by row between their edges */
static void half(capk_canvas *c, float cx, float cy, float n, float wide, float turn, uint32_t color)
{
    float sx = sinf(turn), sy = -cosf(turn);        /* along it */
    int r = (int)n + 1;
    for (int y = -r; y <= r; y++)
        for (int x = -r; x <= r; x++) {
            float along = (float)x * sx + (float)y * sy, across = fabsf((float)x * -sy + (float)y * sx);
            if (along >= 0 && across <= wide * (1 - along / n))
                capk_rect(c, (int)cx + x, (int)cy + y, 1, 1, color);
        }
}

static void draw(capk_canvas *c, uint32_t rim, uint32_t face, uint32_t tick, uint32_t north, uint32_t south)
{
    float w = (float)c->w, m = w / 2;
    capk_circle(c, (int)m, (int)m, (int)(w * 0.30f), rim);
    capk_circle(c, (int)m, (int)m, (int)(w * 0.265f), face);
    for (int i = 0; i < 8; i++) {
        float t = (float)i * 0.7853982f, r = w * 0.225f;
        capk_circle(c, (int)(m + r * sinf(t)), (int)(m - r * cosf(t)), (int)(w * (i % 2 ? 0.008f : 0.014f)), tick);
    }
    half(c, m, m, w * 0.19f, w * 0.052f, 0.5f, north);
    half(c, m, m, w * 0.19f, w * 0.052f, 0.5f + 3.1415927f, south);
    capk_circle(c, (int)m, (int)m, (int)(w * 0.018f), face);
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(38, 56, 84));
    draw(c, RGB(206, 170, 96), RGB(248, 246, 240), RGB(90, 96, 108), RGB(212, 48, 44), RGB(120, 130, 146));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(255, 255, 255), RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255), RGB(130, 130, 130));
}
