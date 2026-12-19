/* music's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * two notes under one beam, over a row of a spectrum's bars */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t note, uint32_t bar)
{
    static const int high[9] = { 5, 9, 14, 10, 16, 12, 8, 11, 6 };
    int w = c->w, u = w / 100;
    capk_clear(c, bg);
    for (int i = 0; i < 9; i++) {
        int h = high[i] * u;
        capk_rect(c, (28 + i * 5) * u, 74 * u - h, 4 * u, h, bar);
    }
    int lx = 42 * u, rx = 64 * u, t = 4 * u;
    for (int i = 0; i < 7 * u; i++) capk_line(c, lx, 30 * u + i, rx, 26 * u + i, 2, note);      /* the beam */
    capk_rect(c, lx - t / 2, 30 * u, t, 24 * u, note);
    capk_rect(c, rx - t / 2, 26 * u, t, 24 * u, note);
    capk_circle(c, lx - 4 * u, 54 * u, 6 * u, note);
    capk_circle(c, rx - 4 * u, 50 * u, 6 * u, note);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(44, 20, 52), RGB(255, 240, 225), RGB(214, 74, 110));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(130, 130, 130));
}
