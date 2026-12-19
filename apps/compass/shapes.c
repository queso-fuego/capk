/* Every shape here is what some straight edges, and perhaps a circle, have in common. In each row of
 * pixels that is one span: solid in the middle, and at its two ends a few pixels that are covered in
 * part, as much as the nearest edge is near. */
#include "shapes.h"
#include <math.h>

#define MAX_EDGES 8

/* the inside is where nx * x + ny * y + d > 0; (nx, ny) is a unit vector */
typedef struct { float nx, ny, d; } edge;
typedef struct {
    edge e[MAX_EDGES];
    int n;
    int round;                          /* and inside this circle */
    point at;
    float r;
} shape;

/* how far inside the shape x, y is, in pixels: below 0 outside */
static float depth(const shape *s, float x, float y)
{
    float d = s->round ? s->r - hypotf(x - s->at.x, y - s->at.y) : INFINITY;
    for (int i = 0; i < s->n; i++) d = fminf(d, s->e[i].nx * x + s->e[i].ny * y + s->e[i].d);
    return d;
}

/* narrows *x0..*x1 to where the shape is at least `in` deep in the row at y: 0 if nowhere */
static int span(const shape *s, float y, float in, float *x0, float *x1)
{
    for (int i = 0; i < s->n; i++) {
        float k = in - s->e[i].ny * y - s->e[i].d, nx = s->e[i].nx;     /* nx * x >= k */
        if (nx > 1e-6f) *x0 = fmaxf(*x0, k / nx);
        else if (nx < -1e-6f) *x1 = fminf(*x1, k / nx);
        else if (k > 0) return 0;
    }
    if (s->round) {
        float r = s->r - in, dy = y - s->at.y, w2 = r * r - dy * dy;
        if (r <= 0 || w2 <= 0) return 0;
        *x0 = fmaxf(*x0, s->at.x - sqrtf(w2));
        *x1 = fminf(*x1, s->at.x + sqrtf(w2));
    }
    return *x0 < *x1;
}

static uint32_t blend(uint32_t under, uint32_t over, float part)
{
    uint32_t f = (uint32_t)(part * 256 + 0.5f), g = 256 - f;
    return (((under & 0xff00ff) * g + (over & 0xff00ff) * f) >> 8 & 0xff00ff) |
           (((under >> 8 & 0xff) * g + (over >> 8 & 0xff) * f) & 0xff00) | 0xff000000u;
}

/* top and bottom: rows it may reach */
static void fill(capk_canvas *c, const shape *s, float top, float bottom, uint32_t color)
{
    int y0 = top < 1 ? 0 : (int)top - 1, y1 = bottom > (float)c->h - 2 ? c->h : (int)bottom + 2;
    for (int y = y0; y < y1; y++) {
        float cy = (float)y + 0.5f, out0 = 0, out1 = (float)c->w, in0 = 0, in1 = (float)c->w;
        if (!span(s, cy, -0.5f, &out0, &out1)) continue;
        int x0 = (int)out0, x1 = (int)ceilf(out1), solid0 = x1, solid1 = x1;
        if (span(s, cy, 0.5f, &in0, &in1)) {        /* the pixels with their centers in there */
            solid0 = (int)ceilf(in0 - 0.5f);
            solid1 = (int)floorf(in1 - 0.5f) + 1;
            if (solid1 < solid0) solid1 = solid0;
        }
        uint32_t *row = c->px + (size_t)y * (size_t)c->stride;
        for (int x = x0; x < x1; x++) {
            if (x == solid0 && solid1 > solid0) {
                capk_rect(c, x, y, solid1 - solid0, 1, color);
                x = solid1 - 1;
                continue;
            }
            float part = depth(s, (float)x + 0.5f, cy) + 0.5f;
            if (part > 0) row[x] = blend(row[x], color, fminf(part, 1));
        }
    }
}

void shape_fill(capk_canvas *c, const point *p, int n, uint32_t color)
{
    shape s = { .n = 0 };
    float area = 0, top = INFINITY, bottom = -INFINITY;
    for (int i = 0; i < n; i++) {
        point q = p[(i + 1) % n];
        area += p[i].x * q.y - q.x * p[i].y;
        top = fminf(top, p[i].y);
        bottom = fmaxf(bottom, p[i].y);
    }
    float way = area > 0 ? 1 : -1;                  /* the corners' order */
    for (int i = 0; i < n && s.n < MAX_EDGES; i++) {
        point q = p[(i + 1) % n];
        float dx = q.x - p[i].x, dy = q.y - p[i].y, len = hypotf(dx, dy);
        if (len < 1e-3f) continue;
        edge e = { -dy / len * way, dx / len * way, 0 };
        e.d = -(e.nx * p[i].x + e.ny * p[i].y);
        s.e[s.n++] = e;
    }
    if (s.n > 2) fill(c, &s, top, bottom, color);
}

void shape_line(capk_canvas *c, point a, point b, float thick, uint32_t color)
{
    float dx = b.x - a.x, dy = b.y - a.y, len = hypotf(dx, dy);
    if (len < 1e-3f) return;
    float x = -dy / len * thick / 2, y = dx / len * thick / 2;
    point p[4] = { { a.x + x, a.y + y }, { b.x + x, b.y + y }, { b.x - x, b.y - y }, { a.x - x, a.y - y } };
    shape_fill(c, p, 4, color);
}

void shape_disc(capk_canvas *c, point at, float r, uint32_t color)
{
    shape s = { .round = 1, .at = at, .r = r };
    fill(c, &s, at.y - r, at.y + r, color);
}

void shape_part(capk_canvas *c, point at, float r, point on, float nx, float ny, uint32_t color)
{
    shape s = { .e = { { nx, ny, -(nx * on.x + ny * on.y) } }, .n = 1, .round = 1, .at = at, .r = r };
    fill(c, &s, at.y - r, at.y + r, color);
}
