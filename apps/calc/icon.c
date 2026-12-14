/* calc's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a calculator with a display and a grid of keys, the = key in the accent color */
#include "capk.h"

typedef struct { uint32_t bg, body, screen, key, op, eq; } colors;

static void draw(capk_canvas *c, const colors *k)
{
    int w = c->w, bw = w * 36 / 100, bh = w * 46 / 100, x = (w - bw) / 2, y = (w - bh) / 2;
    int m = w / 40, kw = (bw - 5 * m) / 4, kh = (bh - bh * 28 / 100 - 5 * m) / 4;
    capk_clear(c, k->bg);
    capk_rect(c, x, y, bw, bh, k->body);
    capk_rect(c, x + m, y + m, bw - 2 * m, bh * 28 / 100 - m, k->screen);
    for (int r = 0; r < 4; r++)
        for (int col = 0; col < 4; col++)
            capk_rect(c, x + m + col * (kw + m), y + bh * 28 / 100 + m + r * (kh + m), kw, kh,
                      r == 3 && col == 3 ? k->eq : col == 3 ? k->op : k->key);
}

void app_icon(capk_canvas *c)
{
    static const colors k = { RGB(50, 100, 170), RGB(30, 32, 40), RGB(200, 220, 200),
                              RGB(246, 244, 238), RGB(150, 155, 165), RGB(240, 140, 60) };
    draw(c, &k);
}

void app_icon_mono(capk_canvas *c)          /* a solid body, the display and keys cut out */
{
    static const colors k = { RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0),
                              RGB(0, 0, 0), RGB(0, 0, 0), RGB(0, 0, 0) };
    draw(c, &k);
}
