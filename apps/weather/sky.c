#include "sky.h"
#include "../compass/shapes.h"
#include <math.h>

typedef struct { capk_canvas *c; float x, y, s; } spot;      /* 0, 0 to 1, 1 is the square */

static point at(const spot *o, float x, float y) { return (point){ o->x + x * o->s, o->y + y * o->s }; }
static void disc(const spot *o, float x, float y, float r, uint32_t color) { shape_disc(o->c, at(o, x, y), r * o->s, color); }
static void stroke(const spot *o, float x0, float y0, float x1, float y1, float thick, uint32_t color)
{
    shape_line(o->c, at(o, x0, y0), at(o, x1, y1), thick * o->s, color);
}

/* its rays from number `from` on, clockwise from the right: those before it are behind a cloud */
static void sun(const spot *o, float x, float y, float r, int from, uint32_t color)
{
    disc(o, x, y, r, color);
    for (int i = from; i < 8; i++) {
        float a = (float)i * 0.7853982f, cs = cosf(a), sn = sinf(a);
        stroke(o, x + cs * r * 1.4f, y + sn * r * 1.4f, x + cs * r * 1.8f, y + sn * r * 1.8f, r * 0.26f, color);
    }
}
static void moon(const spot *o, float x, float y, float r, uint32_t color, uint32_t back)
{
    disc(o, x, y, r, color);
    disc(o, x + r * 0.5f, y - r * 0.35f, r * 0.85f, back);
}

/* its middle at x, w wide, its foot at y; more makes it larger all around */
static void cloud(const spot *o, float x, float y, float w, float more, uint32_t color)
{
    float r = w * 0.19f;
    disc(o, x - w * 0.31f, y - r, r + more, color);
    disc(o, x + w * 0.29f, y - r * 1.1f, r * 1.1f + more, color);
    disc(o, x - w * 0.02f, y - w * 0.30f, w * 0.26f + more, color);
    point p[4] = { at(o, x - w * 0.31f, y - r * 1.4f), at(o, x + w * 0.29f, y - r * 1.4f), at(o, x + w * 0.29f, y + more), at(o, x - w * 0.31f, y + more) };
    shape_fill(o->c, p, 4, color);
}

void sky_draw(capk_canvas *c, capk_box b, int code, int is_day, uint32_t back, int dark)
{
    float s = (float)(b.w < b.h ? b.w : b.h);
    spot o = { c, (float)b.x + ((float)b.w - s) / 2, (float)b.y + ((float)b.h - s) / 2, s };
    uint32_t sunny = dark ? RGB(255, 200, 74) : RGB(244, 166, 20), night = dark ? RGB(220, 226, 246) : RGB(112, 124, 170),
             light = dark ? RGB(176, 188, 206) : RGB(150, 163, 182), heavy = dark ? RGB(122, 135, 156) : RGB(106, 119, 140),
             water = dark ? RGB(98, 176, 255) : RGB(30, 116, 216), snow = dark ? RGB(214, 232, 255) : RGB(96, 160, 222);
    if (code < 0) return;
    if (code == 0) {
        if (is_day) sun(&o, 0.5f, 0.5f, 0.23f, 0, sunny);
        else moon(&o, 0.48f, 0.52f, 0.3f, night, back);
        return;
    }
    int falls = code >= 51, fog = code == 45 || code == 48, showers = (code >= 80 && code <= 86);
    int bright = code <= 2 || showers;                              /* the sun or the moon beside the cloud */
    float foot = falls || fog ? 0.6f : 0.74f, w = code == 1 ? 0.5f : 0.74f, x = code == 1 ? 0.6f : bright ? 0.54f : 0.5f;
    if (bright) {
        float r = code == 1 ? 0.2f : 0.15f, sx = code == 1 ? 0.42f : 0.34f, sy = code == 1 ? 0.42f : foot - 0.36f;
        if (is_day) sun(&o, sx, sy, r, code == 1 ? 3 : 4, sunny);
        else moon(&o, sx - 0.02f, sy, r * 1.35f, night, back);
        cloud(&o, x, foot, w, 0.035f, back);
    }
    cloud(&o, x, foot, w, 0, code == 3 || code == 65 || code == 67 || code == 75 || code == 82 || code >= 95 ? heavy : light);
    if (fog) {
        stroke(&o, 0.2f, 0.71f, 0.72f, 0.71f, 0.055f, light);
        stroke(&o, 0.3f, 0.82f, 0.82f, 0.82f, 0.055f, light);
        return;
    }
    if (!falls) return;
    int flakes = (code >= 71 && code <= 77) || code == 85 || code == 86, ice = code == 56 || code == 57 || code == 66 || code == 67;
    int much = code == 65 || code == 75 || code == 82 || code == 86 || code == 55 || code == 67, small = code >= 51 && code <= 57;
    int storm = code >= 95, n = much ? 4 : code == 61 || code == 71 || code == 80 || code == 51 ? 2 : 3;
    for (int i = 0; i < n; i++) {
        float fx = x + ((float)i - (float)(n - 1) / 2) * (much ? 0.17f : 0.21f), fy = 0.7f + (i & 1 ? 0.09f : 0);
        if (storm && i == 1) continue;                              /* the lightning is there */
        if (flakes || (ice && (i & 1))) disc(&o, fx, fy + 0.05f, 0.042f, snow);
        else stroke(&o, fx + 0.025f, fy, fx - 0.025f, fy + (small ? 0.05f : 0.13f), 0.05f, water);
    }
    if (storm) {
        point p[3] = { at(&o, x + 0.05f, 0.58f), at(&o, x - 0.1f, 0.8f), at(&o, x + 0.03f, 0.8f) };
        point q[3] = { at(&o, x - 0.03f, 0.76f), at(&o, x + 0.1f, 0.76f), at(&o, x - 0.06f, 0.98f) };
        shape_fill(c, p, 3, sunny);
        shape_fill(c, q, 3, sunny);
    }
}
