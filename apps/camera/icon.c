/* camera's launcher icon and its themed version (drawn at build time, see app_icon in
 * capk.h): a camera body with a viewfinder bump, and a lens of rings in the middle */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t bg, uint32_t body, uint32_t ring, uint32_t glass,
                 uint32_t shine)
{
    int w = c->w, cx = w / 2, cy = w * 53 / 100;
    int bw = w * 50 / 100, bh = w * 34 / 100, r = w * 5 / 100;   /* body, corner radius */
    int x0 = cx - bw / 2, y0 = cy - bh / 2;
    capk_clear(c, bg);
    capk_rect(c, x0 + r, y0, bw - 2 * r, bh, body);              /* rounded body */
    capk_rect(c, x0, y0 + r, bw, bh - 2 * r, body);
    capk_circle(c, x0 + r, y0 + r, r, body);
    capk_circle(c, x0 + bw - r - 1, y0 + r, r, body);
    capk_circle(c, x0 + r, y0 + bh - r - 1, r, body);
    capk_circle(c, x0 + bw - r - 1, y0 + bh - r - 1, r, body);
    capk_rect(c, cx - w * 9 / 100, y0 - w * 6 / 100, w * 18 / 100, w * 6 / 100 + r, body);
    capk_circle(c, cx, cy, w * 13 / 100, ring);                  /* the lens */
    capk_circle(c, cx, cy, w * 10 / 100, glass);
    capk_circle(c, cx - w * 3 / 100, cy - w * 3 / 100, w * 2 / 100, shine);
    capk_circle(c, x0 + bw - w * 7 / 100, y0 + w * 6 / 100, w * 2 / 100, ring);   /* flash */
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(32, 40, 52), RGB(226, 230, 236), RGB(52, 60, 74), RGB(40, 110, 200),
         RGB(200, 225, 250));
}

void app_icon_mono(capk_canvas *c)
{
    /* white body; the lens a white disc inside a black ring */
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0));
}
