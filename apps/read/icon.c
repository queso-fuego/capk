/* read's launcher icon and its themed version (drawn at build time, see app_icon in capk.h): an
 * open book, lines of text on its pages and a ribbon down the right one */
#include "capk.h"

/* a page leaning from the spine at x to x + w, its edges rising by drop toward the spine's side */
static void leaf(capk_canvas *c, int x, int y, int w, int h, int drop, uint32_t color)
{
    int n = w < 0 ? -w : w;
    for (int i = 0; i < n; i++)
        capk_rect(c, w < 0 ? x - 1 - i : x + i, y - drop * (n - i) * i * 4 / (n * n) , 1, h, color);
}

static void draw(capk_canvas *c, uint32_t bg, uint32_t cover, uint32_t paper, uint32_t text, uint32_t ribbon)
{
    int w = c->w, mid = w / 2, top = w * 36 / 100, pw = w * 21 / 100, ph = w * 31 / 100, drop = w * 3 / 100;
    int edge = w * 2 / 100, gap = w / 100;
    capk_clear(c, bg);
    leaf(c, mid, top + edge * 2, -(pw + edge), ph, drop, cover);
    leaf(c, mid, top + edge * 2, pw + edge, ph, drop, cover);
    leaf(c, mid - gap, top, -(pw - gap), ph, drop, paper);
    leaf(c, mid + gap, top, pw - gap, ph, drop, paper);
    for (int i = 0; i < 4; i++) {
        int y = top + ph * (22 + 17 * i) / 100, lw = pw * 66 / 100;
        leaf(c, mid - pw * 17 / 100, y, -(i == 3 ? lw / 2 : lw), w / 55, drop / 3, text);
        leaf(c, mid + pw * 17 / 100, y, i == 3 ? lw / 2 : lw, w / 55, drop / 3, text);
    }
    int rx = mid + pw * 66 / 100, rw = w * 4 / 100;
    capk_rect(c, rx, top - drop, rw, ph * 55 / 100, ribbon);
}

void app_icon(capk_canvas *c)
{
    draw(c, RGB(58, 74, 110), RGB(150, 84, 50), RGB(255, 250, 236), RGB(150, 144, 130), RGB(210, 60, 50));
}

void app_icon_mono(capk_canvas *c)          /* white pages, the text and the ribbon cut out */
{
    draw(c, RGB(0, 0, 0), RGB(0, 0, 0), RGB(255, 255, 255), RGB(0, 0, 0), RGB(0, 0, 0));
}
