/* hello's launcher icon (drawn at build time, see app_icon in capk.h): "HI" in the 5x7 font */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, s = w * 9 / 200;                     /* "HI" is 11 x 7 font pixels */
    capk_clear(c, RGB(60, 90, 200));
    capk_text(c, (w - capk_text_width(s, "HI")) / 2 + s / 2, (w - 7 * s) / 2 + s / 2, s,
              RGB(30, 45, 120), "HI");                 /* shadow */
    capk_text(c, (w - capk_text_width(s, "HI")) / 2, (w - 7 * s) / 2, s, RGB(255, 255, 255), "HI");
}

void app_icon_mono(capk_canvas *c)
{
    int w = c->w, s = w * 9 / 200;
    capk_text(c, (w - capk_text_width(s, "HI")) / 2, (w - 7 * s) / 2, s, RGB(255, 255, 255), "HI");
}
