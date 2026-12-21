/* weather's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): the sun behind
 * a cloud */
#include "capk.h"

static void cloud(capk_canvas *c, int more, uint32_t color)
{
    int w = c->w, x = w * 53 / 100, foot = w * 66 / 100;
    capk_circle(c, x - w * 14 / 100, foot - w * 8 / 100, w * 8 / 100 + more, color);
    capk_circle(c, x + w * 13 / 100, foot - w * 9 / 100, w * 9 / 100 + more, color);
    capk_circle(c, x - w / 100, foot - w * 14 / 100, w * 12 / 100 + more, color);
    capk_rect(c, x - w * 14 / 100, foot - w * 11 / 100, w * 27 / 100, w * 11 / 100 + more, color);
}

static void draw(capk_canvas *c, uint32_t back, uint32_t sun, uint32_t white)
{
    int w = c->w, x = w * 41 / 100, y = w * 41 / 100;
    static const int ray[8][2] = { { 100, 0 }, { 71, 71 }, { 0, 100 }, { -71, 71 }, { -100, 0 }, { -71, -71 }, { 0, -100 }, { 71, -71 } };
    capk_circle(c, x, y, w * 10 / 100, sun);
    for (int i = 0; i < 8; i++)
        capk_line(c, x + w * ray[i][0] * 14 / 10000, y + w * ray[i][1] * 14 / 10000,
                  x + w * ray[i][0] * 18 / 10000, y + w * ray[i][1] * 18 / 10000, w * 3 / 100, sun);
    cloud(c, w * 25 / 1000, back);
    cloud(c, 0, white);
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(38, 122, 202));
    draw(c, RGB(38, 122, 202), RGB(255, 208, 84), RGB(248, 251, 255));
}
void app_icon_mono(capk_canvas *c) { draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255)); }
