/* scan's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): the
 * corners of a viewfinder around a QR code's finder patterns, and a line across */
#include "capk.h"

static void finder(capk_canvas *c, int x, int y, int m, uint32_t dark, uint32_t light)
{
    capk_rect(c, x, y, 5 * m, 5 * m, dark);
    capk_rect(c, x + m, y + m, 3 * m, 3 * m, light);
    capk_rect(c, x + 3 * m / 2, y + 3 * m / 2, 2 * m, 2 * m, dark);
}

static void draw(capk_canvas *c, uint32_t bg, uint32_t ink, uint32_t frame, uint32_t line)
{
    int w = c->w, m = w * 27 / 1000, th = w / 40;
    int a = w * 30 / 100, b = w - a, arm = w * 9 / 100;
    capk_clear(c, bg);
    for (int i = 0; i < 4; i++) {
        int x = i & 1 ? b : a, y = i & 2 ? b : a;
        capk_rect(c, i & 1 ? x - arm : x, i & 2 ? y - th : y, arm, th, frame);
        capk_rect(c, i & 1 ? x - th : x, i & 2 ? y - arm : y, th, arm, frame);
    }
    int n = 12 * m, x = (w - n) / 2, y = (w - n) / 2;
    finder(c, x, y, m, ink, bg);
    finder(c, x + 7 * m, y, m, ink, bg);
    finder(c, x, y + 7 * m, m, ink, bg);
    static const unsigned char dots[5] = { 0x15, 0x0a, 0x1d, 0x06, 0x13 };
    for (int j = 0; j < 5; j++)
        for (int i = 0; i < 5; i++)
            if (dots[j] >> i & 1) capk_rect(c, x + (7 + i) * m, y + (7 + j) * m, m, m, ink);
    capk_rect(c, a + th, w / 2 - th / 4, b - a - 2 * th, th / 2, line);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(38, 50, 92), RGB(255, 255, 255), RGB(120, 214, 190), RGB(255, 96, 84));
}

void app_icon_mono(capk_canvas *c)
{
    draw(c, RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255), RGB(0, 0, 0));
}
