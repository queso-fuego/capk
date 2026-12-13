/* keys' launcher icon (drawn at build time, see app_icon in capk.h): four piano keys */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, kw = w * 11 / 100, gap = w / 100, x0 = (w - 4 * kw) / 2, y0 = w * 30 / 100,
        h = w * 40 / 100;
    capk_clear(c, RGB(26, 28, 34));
    capk_rect(c, x0 - gap, y0 - gap, 4 * kw + gap, h + 2 * gap, RGB(70, 130, 220));
    for (int i = 0; i < 4; i++) capk_rect(c, x0 + i * kw, y0, kw - gap, h, RGB(245, 245, 240));
    for (int i = 1; i < 3; i++)              /* C D E F: black keys after C and D */
        capk_rect(c, x0 + i * kw - kw * 3 / 10 - gap / 2, y0, kw * 6 / 10, h * 6 / 10, RGB(26, 28, 34));
}
