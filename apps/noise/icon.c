/* noise's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): a moon over
 * three lines, the upper one a hiss and the lower ones ever calmer */
#include "capk.h"
#include <math.h>

static void draw(capk_canvas *c, uint32_t moon, uint32_t behind, const uint32_t line[3])
{
    static const float high[3] = { 0.034f, 0.028f, 0.018f }, times[3] = { 8, 5, 2.5f };
    float w = (float)c->w;
    capk_circle(c, (int)(w * 0.52f), (int)(w * 0.345f), (int)(w * 0.115f), moon);
    capk_circle(c, (int)(w * 0.575f), (int)(w * 0.305f), (int)(w * 0.095f), behind);
    for (int i = 0; i < 3; i++)
        for (int k = 0; k <= 2000; k++) {
            float t = (float)k / 2000, a = sinf(t * 3.1415927f);
            float y = 0.525f + 0.092f * (float)i + high[i] * a * sinf(t * times[i] * 6.2831853f);
            capk_circle(c, (int)(w * (0.27f + 0.46f * t)), (int)(w * y), (int)(w * 0.0125f), line[i]);
        }
}

void app_icon(capk_canvas *c)
{
    uint32_t sky = RGB(30, 34, 72);
    capk_clear(c, sky);
    draw(c, RGB(255, 226, 150), sky, (uint32_t[]){ RGB(240, 242, 250), RGB(244, 144, 184), RGB(204, 146, 100) });
}

void app_icon_mono(capk_canvas *c)
{
    uint32_t on = RGB(255, 255, 255);
    draw(c, on, RGB(0, 0, 0), (uint32_t[]){ on, on, on });
}
