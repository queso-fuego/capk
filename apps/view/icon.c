/* view's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a picture of hills under a sun, in a frame */
#include "capk.h"

typedef struct { uint32_t bg, frame, sky, sun, far, near; } colors;

/* a hill: a triangle with its top at x, y, as wide at the bottom as it is tall times 2.4 */
static void hill(capk_canvas *c, int x, int y, int bottom, int left, int right, uint32_t color)
{
    for (int j = y; j < bottom; j++) {
        int half = (j - y) * 12 / 10;
        int x0 = x - half < left ? left : x - half, x1 = x + half > right ? right : x + half;
        capk_rect(c, x0, j, x1 - x0 + 1, 1, color);
    }
}

static void draw(capk_canvas *c, const colors *k)
{
    int w = c->w, fw = w * 44 / 100, fh = w * 36 / 100, fx = (w - fw) / 2, fy = (w - fh) / 2;
    int b = w / 36;                                     /* the frame's border */
    int l = fx + b, r = fx + fw - b, t = fy + b, bot = fy + fh - b;
    capk_clear(c, k->bg);
    capk_rect(c, fx, fy, fw, fh, k->frame);
    capk_rect(c, l, t, r - l, bot - t, k->sky);
    capk_circle(c, l + (r - l) * 74 / 100, t + (bot - t) * 30 / 100, w * 5 / 100, k->sun);
    hill(c, l + (r - l) * 64 / 100, t + (bot - t) * 42 / 100, bot, l, r - 1, k->far);
    hill(c, l + (r - l) * 30 / 100, t + (bot - t) * 30 / 100, bot, l, r - 1, k->near);
}

void app_icon(capk_canvas *c)
{
    static const colors k = { RGB(40, 104, 150), RGB(246, 244, 238), RGB(150, 200, 240),
                              RGB(255, 200, 60), RGB(70, 150, 100), RGB(40, 110, 70) };
    draw(c, &k);
}

void app_icon_mono(capk_canvas *c)          /* the frame, hills and sun white, the sky clear */
{
    static const colors k = { RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0),
                              RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255) };
    draw(c, &k);
}
