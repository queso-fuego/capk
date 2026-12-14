/* devinfo's launcher icon (drawn at build time, see app_icon in capk.h): a phone with an
 * "i" on its screen */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, pw = w * 30 / 100, ph = w * 50 / 100, px = (w - pw) / 2, py = (w - ph) / 2;
    int b = w / 40;                                     /* the phone's border */
    capk_clear(c, RGB(90, 70, 160));
    capk_rect(c, px, py, pw, ph, RGB(30, 28, 44));
    capk_rect(c, px + b, py + 2 * b, pw - 2 * b, ph - 4 * b, RGB(240, 238, 250));
    int cx = w / 2, stem = w / 18;
    capk_circle(c, cx, py + ph * 32 / 100, stem * 7 / 10, RGB(90, 70, 160));
    capk_rect(c, cx - stem / 2, py + ph * 43 / 100, stem, ph * 34 / 100, RGB(90, 70, 160));
}
