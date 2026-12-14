/* keys' launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * four piano keys */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t frame, uint32_t white, uint32_t black)
{
    int w = c->w, kw = w * 11 / 100, gap = w / 100, x0 = (w - 4 * kw) / 2, y0 = w * 30 / 100,
        h = w * 40 / 100;
    capk_clear(c, bg);
    capk_rect(c, x0 - gap, y0 - gap, 4 * kw + gap, h + 2 * gap, frame);
    for (int i = 0; i < 4; i++) capk_rect(c, x0 + i * kw, y0, kw - gap, h, white);
    for (int i = 1; i < 3; i++)              /* C D E F: black keys after C and D */
        capk_rect(c, x0 + i * kw - kw * 3 / 10 - gap / 2, y0, kw * 6 / 10, h * 6 / 10, black);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(26, 28, 34), RGB(70, 130, 220), RGB(245, 245, 240), RGB(26, 28, 34));
}

void app_icon_mono(capk_canvas *c)          /* white keys, the black ones cut out */
{
    draw(c, RGB(0, 0, 0), RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0));
}
