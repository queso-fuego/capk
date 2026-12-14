/* snake's launcher icon and its themed version (drawn at build time, see app_icon in capk.h):
 * a green snake bending toward a red apple on a dark board */
#include "capk.h"

typedef struct { uint32_t tail, body, head, eye, apple, stem; } colors;

/* the snake and the apple, on whatever is drawn already */
static void draw(capk_canvas *c, const colors *k)
{
    int w = c->w, cell = w * 17 / 200, x0 = (w - 6 * cell) / 2, y0 = (w - 6 * cell) / 2;
    int r = cell * 45 / 100;
    /* the path in cells, from the tail to the head */
    static const int path[][2] = { { 0, 4 }, { 2, 4 }, { 2, 1 }, { 5, 1 }, { 5, 2 } };
    int n = (int)(sizeof path / sizeof *path);
    for (int i = 0; i + 1 < n; i++) {
        uint32_t color = i < 2 ? k->tail : k->body;
        int ax = x0 + path[i][0] * cell + cell / 2, ay = y0 + path[i][1] * cell + cell / 2;
        int bx = x0 + path[i + 1][0] * cell + cell / 2, by = y0 + path[i + 1][1] * cell + cell / 2;
        int lx = ax < bx ? ax : bx, ly = ay < by ? ay : by;
        if (ay == by) capk_rect(c, lx, ay - r, (ax > bx ? ax - bx : bx - ax), 2 * r + 1, color);
        else capk_rect(c, ax - r, ly, 2 * r + 1, (ay > by ? ay - by : by - ay), color);
        capk_circle(c, ax, ay, r, color);
    }
    int hx = x0 + 5 * cell + cell / 2, hy = y0 + 2 * cell + cell / 2;   /* the head, going down */
    capk_circle(c, hx, hy, r + r / 8, k->head);
    capk_circle(c, hx - cell / 5, hy + cell / 8, cell / 11, k->eye);
    capk_circle(c, hx + cell / 5, hy + cell / 8, cell / 11, k->eye);
    int fx = x0 + 5 * cell + cell / 2, fy = y0 + 4 * cell + cell / 2;   /* the apple */
    capk_circle(c, fx, fy + cell / 16, cell * 34 / 100, k->apple);
    capk_rect(c, fx, fy - cell * 34 / 100 - cell / 10, cell / 7, cell / 6, k->stem);
}

void app_icon(capk_canvas *c)
{
    static const colors k = { RGB(60, 160, 100), RGB(130, 215, 100), RGB(160, 235, 100),
                              RGB(18, 22, 30), RGB(235, 75, 60), RGB(90, 185, 70) };
    int w = c->w, cell = w * 17 / 200, x0 = (w - 6 * cell) / 2, y0 = (w - 6 * cell) / 2;
    capk_clear(c, RGB(18, 22, 30));
    for (int y = -8; y < 14; y++)                     /* the board, past every edge */
        for (int x = -8; x < 14; x++)
            capk_rect(c, x0 + x * cell, y0 + y * cell, cell, cell,
                      (x + y) % 2 ? RGB(35, 42, 53) : RGB(30, 36, 46));
    draw(c, &k);
}

void app_icon_mono(capk_canvas *c)                    /* no board */
{
    static const colors k = { RGB(255, 255, 255), RGB(255, 255, 255), RGB(255, 255, 255),
                              RGB(0, 0, 0), RGB(255, 255, 255), RGB(255, 255, 255) };
    draw(c, &k);
}
