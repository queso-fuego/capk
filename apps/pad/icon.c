/* pad's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a sheet with lines of text and a cursor */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t sheet, uint32_t text, uint32_t cursor)
{
    int w = c->w, x0 = w * 33 / 100, y0 = w * 27 / 100, sw = w * 34 / 100, sh = w * 46 / 100;
    capk_clear(c, bg);
    capk_rect(c, x0, y0, sw, sh, sheet);
    static const int lens[4] = { 80, 64, 72, 40 };     /* line lengths, % of the line width */
    int lx = x0 + sw / 8, lw = sw * 3 / 4, lh = w / 36;
    for (int i = 0; i < 4; i++)
        capk_rect(c, lx, y0 + sh / 7 + i * sh / 6, lw * lens[i] / 100, lh, text);
    capk_rect(c, lx + lw * 40 / 100 + lh, y0 + sh / 7 + 3 * sh / 6 - lh, lh, lh * 3, cursor);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(40, 120, 110), RGB(250, 248, 236), RGB(90, 96, 104), RGB(230, 90, 60));
}

void app_icon_mono(capk_canvas *c)          /* a white sheet, the text and cursor cut out */
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(0, 0, 0));
}
