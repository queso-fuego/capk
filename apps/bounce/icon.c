/* bounce's launcher icon and its themed version (drawn at build time, see app_icon in
 * capk.h): a ball that has just bounced, with the dotted path it took */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t floor, uint32_t trail, uint32_t ball,
                 uint32_t shine)
{
    int w = c->w, floor_y = w * 66 / 100, r = w * 8 / 100, dot = w / 80;
    capk_clear(c, bg);
    capk_rect(c, 0, floor_y, w, w / 60, floor);
    /* the fall: dots along a parabola from the upper left down to the floor */
    for (int i = 0; i <= 6; i++) {
        float t = i / 6.0f, x = 0.26f + 0.24f * t, y = 0.30f + (0.66f - 0.30f) * t * t;
        capk_circle(c, (int)(x * w), (int)(y * w) - dot, dot, trail);
    }
    int bx = w * 62 / 100, by = floor_y - r - w * 8 / 100;   /* on its way back up */
    capk_circle(c, bx, by, r, ball);
    capk_circle(c, bx - r / 3, by - r / 3, r / 4, shine);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(22, 26, 44), RGB(60, 70, 100), RGB(110, 120, 160), RGB(240, 120, 60),
         RGB(252, 200, 170));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
         RGB(0, 0, 0));
}
