/* maze's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a glass marble among wooden walls, and a hole */
#include "capk.h"

/* in hundredths of the icon */
static const struct { int x, y, w, h; } walls[] = {
    { 0, 24, 62, 7 }, { 24, 24, 7, 34 }, { 24, 73, 100, 7 }, { 55, 46, 7, 34 }, { 55, 46, 22, 7 }, { 73, 0, 7, 32 },
};
#define WALLS (int)(sizeof walls / sizeof *walls)

static void wall(capk_canvas *c, int i, int shift, uint32_t color)
{
    int w = c->w;
    capk_rect(c, walls[i].x * w / 100 + shift, walls[i].y * w / 100 + shift, walls[i].w * w / 100, walls[i].h * w / 100, color);
}

void app_icon(capk_canvas *c)
{
    int w = c->w;
    capk_clear(c, RGB(168, 104, 56));
    for (int i = 0; i < 12; i++)                            /* the grain */
        capk_rect(c, (i * 9 + i * i % 4) * w / 100, 0, (1 + i % 3) * w / 100, w, RGB(156, 94, 49));
    capk_circle(c, 67 * w / 100, 62 * w / 100, 7 * w / 100, RGB(40, 20, 12));
    for (int i = 0; i < WALLS; i++) wall(c, i, 3 * w / 100, RGB(104, 60, 32));
    capk_circle(c, 46 * w / 100, 64 * w / 100, 11 * w / 100, RGB(104, 60, 32));
    for (int i = 0; i < WALLS; i++) wall(c, i, 0, RGB(244, 206, 144));
    int x = 43 * w / 100, y = 60 * w / 100, r = 11 * w / 100;
    capk_circle(c, x, y, r, RGB(24, 66, 150));
    capk_circle(c, x - r / 14, y - r / 14, r * 88 / 100, RGB(44, 104, 214));
    capk_circle(c, x + r * 22 / 100, y + r * 30 / 100, r * 48 / 100, RGB(96, 160, 244));
    capk_circle(c, x - r * 36 / 100, y - r * 38 / 100, r * 24 / 100, RGB(255, 255, 255));
}

void app_icon_mono(capk_canvas *c)
{
    int w = c->w;
    for (int i = 0; i < WALLS; i++) wall(c, i, 0, RGB(150, 150, 150));
    capk_circle(c, 43 * w / 100, 60 * w / 100, 11 * w / 100, RGB(255, 255, 255));
    capk_circle(c, 39 * w / 100, 56 * w / 100, 3 * w / 100, RGB(0, 0, 0));
    capk_circle(c, 67 * w / 100, 62 * w / 100, 6 * w / 100, RGB(255, 255, 255));
    capk_circle(c, 67 * w / 100, 62 * w / 100, 4 * w / 100, RGB(0, 0, 0));
}
