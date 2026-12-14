/* calc's launcher icon (drawn at build time, see app_icon in capk.h): a calculator with a
 * display and a grid of keys, the = key in the accent color */
#include "capk.h"

void app_icon(capk_canvas *c)
{
    int w = c->w, bw = w * 36 / 100, bh = w * 46 / 100, x = (w - bw) / 2, y = (w - bh) / 2;
    int m = w / 40, k = (bw - 5 * m) / 4, kh = (bh - bh * 28 / 100 - 5 * m) / 4;
    capk_clear(c, RGB(50, 100, 170));
    capk_rect(c, x, y, bw, bh, RGB(30, 32, 40));
    capk_rect(c, x + m, y + m, bw - 2 * m, bh * 28 / 100 - m, RGB(200, 220, 200));
    for (int r = 0; r < 4; r++)
        for (int col = 0; col < 4; col++) {
            uint32_t color = r == 3 && col == 3 ? RGB(240, 140, 60)
                           : col == 3 ? RGB(150, 155, 165) : RGB(246, 244, 238);
            capk_rect(c, x + m + col * (k + m), y + bh * 28 / 100 + m + r * (kh + m), k, kh, color);
        }
}
