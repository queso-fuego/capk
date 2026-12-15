/* gltests' launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a fountain: jets that rise from a point and arc over to both sides, ending in drops */
#include "capk.h"
#include <math.h>

static void draw(capk_canvas *c, uint32_t bg, const uint32_t ink[3])
{
    int w = c->w, th = w * 22 / 1000;
    capk_clear(c, bg);
    /* jets from (0.5, 0.74): arcs over to both sides, each ending in two drops; the middle
       one rises with a drop on top */
    static const float vx[5] = { -0.3f, -0.16f, 0.0f, 0.16f, 0.3f };
    static const int color[5] = { 2, 1, 0, 1, 2 };
    const float vy = 1.3f, g = 2.6f;
    for (int j = 0; j < 5; j++) {
        float end = j == 2 ? 0.38f : 0.72f, x0 = 0.5f, y0 = 0.74f;
        for (float t = 0.02f; t <= end + 0.001f; t += 0.02f) {
            float x = 0.5f + vx[j] * t, y = 0.74f - vy * t + 0.5f * g * t * t;
            capk_line(c, (int)(x0 * w), (int)(y0 * w), (int)(x * w), (int)(y * w), th,
                      ink[color[j]]);
            x0 = x;
            y0 = y;
        }
        for (int k = 1; k <= 2; k++) {
            float t = end + k * 0.09f;
            if (j == 2) t = end + 0.07f;
            float x = 0.5f + vx[j] * t, y = 0.74f - vy * t + 0.5f * g * t * t;
            capk_circle(c, (int)(x * w), (int)(y * w), th * (4 - k) / 3, ink[color[j]]);
            if (j == 2) break;
        }
    }
    capk_circle(c, w / 2, w * 74 / 100, th * 2, ink[0]);
}

void app_icon(capk_canvas *c)
{
    static const uint32_t ink[3] = { RGB(150, 220, 255), RGB(120, 110, 255), RGB(255, 190, 90) };
    draw(c, RGB(24, 30, 72), ink);
}

void app_icon_mono(capk_canvas *c)
{
    static const uint32_t ink[3] = { RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255) };
    draw(c, RGB(0, 0, 0), ink);
}
