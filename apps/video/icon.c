/* video's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a strip of film, its holes above and below, and a play triangle on the picture */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t film, uint32_t picture, uint32_t play)
{
    int w = c->w, u = w / 100;
    capk_clear(c, bg);
    capk_rect(c, 25 * u, 28 * u, 50 * u, 44 * u, film);
    for (int i = 0; i < 6; i++) {
        capk_rect(c, (27 * 2 + i * 16) * u / 2, 30 * u, 5 * u, 4 * u, bg);
        capk_rect(c, (27 * 2 + i * 16) * u / 2, 66 * u, 5 * u, 4 * u, bg);
    }
    capk_rect(c, 25 * u, 37 * u, 50 * u, 26 * u, picture);
    for (int i = 0; i < 20 * u; i++) {
        int d = i < 10 * u ? i : 20 * u - 1 - i;
        capk_rect(c, 43 * u, 40 * u + i, (2 * d + 1) * 17 / 20, 1, play);
    }
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(12, 44, 54), RGB(236, 244, 240), RGB(22, 128, 136), RGB(255, 214, 110));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(190, 190, 190), RGB(0, 0, 0), RGB(255, 255, 255));
}
