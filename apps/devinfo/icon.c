/* devinfo's launcher icon and its themed version (drawn at build time, see app_icon in
 * capk.h): a phone with an "i" on its screen */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t body, uint32_t screen, uint32_t glyph)
{
    int w = c->w, pw = w * 30 / 100, ph = w * 50 / 100, px = (w - pw) / 2, py = (w - ph) / 2;
    int b = w / 40;                                     /* the phone's border */
    capk_clear(c, bg);
    capk_rect(c, px, py, pw, ph, body);
    capk_rect(c, px + b, py + 2 * b, pw - 2 * b, ph - 4 * b, screen);
    int cx = w / 2, stem = w / 18;
    capk_circle(c, cx, py + ph * 32 / 100, stem * 7 / 10, glyph);
    capk_rect(c, cx - stem / 2, py + ph * 43 / 100, stem, ph * 34 / 100, glyph);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(90, 70, 160), RGB(30, 28, 44), RGB(240, 238, 250), RGB(90, 70, 160));
}

void app_icon_mono(capk_canvas *c)          /* the phone's outline, the "i" inside it */
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(255, 255, 255));
}
