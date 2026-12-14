/* tilt's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * marbles piled up in the low corner of a tilted board */
#include "capk.h"

static const struct { float x, y, r; unsigned red, green, blue; } marbles[5] = {
    { 0.385f, 0.615f, 0.095f, 230, 70, 60 },
    { 0.575f, 0.630f, 0.080f, 60, 150, 230 },
    { 0.420f, 0.430f, 0.085f, 250, 170, 40 },
    { 0.590f, 0.465f, 0.060f, 80, 190, 90 },
    { 0.700f, 0.600f, 0.050f, 240, 220, 70 },
};

static void marble(capk_canvas *c, float fx, float fy, float fr, unsigned r, unsigned g, unsigned b)
{
    int w = c->w, x = (int)(fx * w), y = (int)(fy * w), rad = (int)(fr * w), o = rad / 12;
    capk_circle(c, x, y, rad, RGB(r * 3 / 5, g * 3 / 5, b * 3 / 5));
    capk_circle(c, x - o, y - o, rad * 86 / 100, RGB(r, g, b));
    capk_circle(c, x - rad * 35 / 100, y - rad * 35 / 100, rad / 4,
                RGB(r + (255 - r) * 3 / 4, g + (255 - g) * 3 / 4, b + (255 - b) * 3 / 4));
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(46, 84, 64));
    for (int i = 0; i < 5; i++)
        marble(c, marbles[i].x, marbles[i].y, marbles[i].r, marbles[i].red, marbles[i].green,
               marbles[i].blue);
}

/* white marbles, each cut out of the ones drawn before it by a black rim */
void app_icon_mono(capk_canvas *c)
{
    int w = c->w, rim = w / 60;
    for (int i = 0; i < 5; i++) {
        int x = (int)(marbles[i].x * w), y = (int)(marbles[i].y * w), rad = (int)(marbles[i].r * w);
        capk_circle(c, x, y, rad + rim, RGB(0, 0, 0));
        capk_circle(c, x, y, rad, RGB(255, 255, 255));
    }
}
