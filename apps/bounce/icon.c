/* bounce's launcher icon (drawn at build time, see app_icon in capk.h): a ball that has just
 * bounced, with the dotted path it took */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, floor_y = w * 66 / 100, r = w * 8 / 100, dot = w / 80;
    capk_clear(c, RGB(22, 26, 44));
    capk_rect(c, 0, floor_y, w, w / 60, RGB(60, 70, 100));
    /* the fall: dots along a parabola from the upper left down to the floor */
    for (int i = 0; i <= 6; i++) {
        float t = i / 6.0f, x = 0.26f + 0.24f * t, y = 0.30f + (0.66f - 0.30f) * t * t;
        capk_circle(c, (int)(x * w), (int)(y * w) - dot, dot, RGB(110, 120, 160));
    }
    int bx = w * 62 / 100, by = floor_y - r - w * 8 / 100;   /* on its way back up */
    capk_circle(c, bx, by, r, RGB(240, 120, 60));
    capk_circle(c, bx - r / 3, by - r / 3, r / 4, RGB(252, 200, 170));
}
