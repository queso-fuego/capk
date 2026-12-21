/* blue's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): the phone in the
 * middle, and what is near on rings around it */
#include "capk.h"

static void draw(capk_canvas *c, uint32_t back, uint32_t ring, uint32_t phone, uint32_t thing)
{
    int w = c->w, m = w / 2, t = w * 25 / 1000;
    for (int r = w * 25 / 100; r > w / 10; r -= w * 12 / 100) {
        capk_circle(c, m, m, r, ring);
        capk_circle(c, m, m, r - t, back);
    }
    capk_circle(c, m, m, w * 4 / 100, phone);
    static const int at[][3] = { { 17, -17, 5 }, { -23, 9, 4 }, { -7, -10, 3 } };    /* hundredths of w */
    for (int i = 0; i < 3; i++) {
        int x = m + w * at[i][0] / 100, y = m + w * at[i][1] / 100, r = w * at[i][2] / 100;
        capk_circle(c, x, y, r + t, back);
        capk_circle(c, x, y, r, thing);
    }
}

void app_icon(capk_canvas *c)
{
    capk_clear(c, RGB(20, 66, 150));
    draw(c, RGB(20, 66, 150), RGB(104, 158, 238), RGB(255, 255, 255), RGB(255, 205, 92));
}

void app_icon_mono(capk_canvas *c)
{
    uint32_t on = RGB(255, 255, 255);
    draw(c, RGB(0, 0, 0), on, on, on);
}
