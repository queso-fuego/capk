/* Finding QR codes in a picture: black and white by the brightness around each place; the three
 * finder patterns, dark and light in the ratio 1 1 3 1 1 along any line through them; from their
 * places and sizes, the perspective, improved until the modules that every code has fit best; then
 * the modules are read off. */
#include "codes.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { DARK = 1, SEEN = 2 };

typedef struct { int w, h; uint8_t *px; } bitmap;       /* DARK: 1, and SEEN in a pattern's middle */

typedef struct { uint8_t lo, hi, mean, mid; } block;    /* of 8 x 8 pixels */

/* Dark or light, after the mean brightness of the 40 x 40 pixels around each block. A block that is
   all alike says nothing about where dark ends: it counts as light, unless those beside it say
   otherwise. How alike that is depends on the noise: what the quietest quarter of the blocks has. */
static int threshold(const uint8_t *gray, bitmap *b)
{
    int w = b->w, h = b->h, bw = (w + 7) / 8, bh = (h + 7) / 8;
    block *blocks = malloc((size_t)bw * bh * sizeof *blocks);
    if (!blocks) return -1;
    int ranges[256] = {0}, alike = 0;
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            int x1 = bx * 8 + 8 < w ? bx * 8 + 8 : w, y1 = by * 8 + 8 < h ? by * 8 + 8 : h;
            int sum = 0, n = 0, lo = 255, hi = 0;
            for (int y = by * 8; y < y1; y++)
                for (int x = bx * 8; x < x1; x++, n++) {
                    int v = gray[y * w + x];
                    sum += v;
                    if (v < lo) lo = v;
                    if (v > hi) hi = v;
                }
            blocks[by * bw + bx] = (block){ (uint8_t)lo, (uint8_t)hi, (uint8_t)(sum / n), 0 };
            ranges[hi - lo]++;
        }
    for (int n = 0; alike < 255 && (n += ranges[alike]) < bw * bh / 4; alike++) {}
    alike = alike * 3 / 2;
    alike = alike < 24 ? 24 : alike > 72 ? 72 : alike;
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            block *p = blocks + by * bw + bx;
            p->mid = p->mean;
            if (p->hi - p->lo > alike) continue;
            p->mid = p->lo / 2;
            if (!bx || !by) continue;
            int near = (p[-1].mid * 2 + p[-bw].mid + p[-bw - 1].mid) / 4;
            if (p->lo < near) p->mid = (uint8_t)near;
        }
    for (int by = 0; by < bh; by++)
        for (int bx = 0; bx < bw; bx++) {
            int sum = 0;
            for (int dy = -2; dy <= 2; dy++)
                for (int dx = -2; dx <= 2; dx++) {
                    int x = bx + dx, y = by + dy;
                    sum += blocks[(y < 0 ? 0 : y < bh ? y : bh - 1) * bw + (x < 0 ? 0 : x < bw ? x : bw - 1)].mid;
                }
            int x1 = bx * 8 + 8 < w ? bx * 8 + 8 : w, y1 = by * 8 + 8 < h ? by * 8 + 8 : h;
            for (int y = by * 8; y < y1; y++)
                for (int x = bx * 8; x < x1; x++) b->px[y * w + x] = gray[y * w + x] * 25 <= sum;
        }
    free(blocks);
    return 0;
}

/* ------------------------------------------------------------------ finder patterns */

typedef struct { float x, y, area; } finder;            /* the middle, 3 x 3 modules: its center */
enum { MAX_FINDERS = 48 };

static int ratio_ok(const int r[5])
{
    int all = r[0] + r[1] + r[2] + r[3] + r[4];
    if (all < 7) return 0;
    float m = (float)all / 7, slack = m * 0.6f + 0.3f;
    for (int i = 0; i < 5; i++)
        if (fabsf((float)r[i] - (i == 2 ? 3 : 1) * m) > (i == 2 ? 2 : 1) * slack) return 0;
    return 1;
}

/* the pattern's five runs down the column x through y: 1 if they fit; *mid: how long the middle is */
static int check_down(const bitmap *b, int x, int y, int limit, int *mid)
{
    int r[5] = {0};
    for (int side = 0; side < 2; side++)
        for (int d = side ? 1 : -1, i = 2, v = y + (side ? 1 : 0); ; v += d) {
            if (v < 0 || v >= b->h) { if (i == 0 || i == 4) break; return 0; }
            if ((b->px[v * b->w + x] & DARK) != (i % 2 == 0)) {
                i += d;
                if (i < 0 || i > 4) break;
            }
            if (++r[i] > limit) return 0;
        }
    *mid = r[2];
    return ratio_ok(r);
}

/* The patch of pixels that are `from` around x, y, made `to`: its center and area. 0 if it has over
   max pixels, and then only part of it is. */
static int fill(bitmap *b, int x, int y, int from, int to, int max, finder *f)
{
    enum { DEEP = 4096 };
    int stack[DEEP], n = 0, area = 0, whole = 1;
    float sx = 0, sy = 0;
    stack[n++] = y * b->w + x;
    b->px[y * b->w + x] = (uint8_t)to;
    while (n) {
        int at = stack[--n], ax = at % b->w, ay = at / b->w;
        if (++area > max) return 0;
        sx += (float)(ax - x);
        sy += (float)(ay - y);
        const int next[4] = { ax ? at - 1 : -1, ax + 1 < b->w ? at + 1 : -1,
                              ay ? at - b->w : -1, ay + 1 < b->h ? at + b->w : -1 };
        for (int i = 0; i < 4; i++) {
            if (next[i] < 0 || b->px[next[i]] != from) continue;
            if (n == DEEP) { whole = 0; continue; }
            b->px[next[i]] = (uint8_t)to;
            stack[n++] = next[i];
        }
    }
    *f = (finder){ (float)x + sx / (float)area + 0.5f, (float)y + sy / (float)area + 0.5f, (float)area };
    return whole;
}

/* the dark patch around x, y, marked as seen, unless it has over max pixels: a speck at the edge of
   a pattern must not hide it */
static int patch(bitmap *b, int x, int y, int max, finder *f)
{
    if (fill(b, x, y, DARK, DARK | SEEN, max, f)) return 1;
    fill(b, x, y, DARK | SEEN, DARK, b->w * b->h, f);
    return 0;
}

/* Whether it is a pattern all around, not only along two lines by chance: in 16 directions from the
   middle, one and a half modules are dark, one is light, one dark, as long as these come out in each. */
static int all_around(const bitmap *b, const finder *f)
{
    static const float way[4][2] = { { 1, 0 }, { 0.9239f, 0.3827f }, { 0.7071f, 0.7071f }, { 0.3827f, 0.9239f } };
    float reach = 4 * sqrtf(f->area);
    int good = 0;
    for (int i = 0; i < 16; i++) {
        float x = way[i % 4][0], y = way[i % 4][1], dx = i & 4 ? -y : x, dy = i & 4 ? x : y, run[3] = {0};
        if (i & 8) { dx = -dx; dy = -dy; }
        int k = 0;
        for (float d = 0; d < reach && k < 3; d += 0.5f) {
            float px = f->x + d * dx, py = f->y + d * dy;
            int in = px >= 0 && py >= 0 && px < (float)b->w && py < (float)b->h;
            int dark = in ? b->px[(int)py * b->w + (int)px] & DARK : 0;
            if (dark == k % 2) k++;
            if (k < 3) run[k] += 0.5f;
        }
        float m = (run[0] + run[1] + run[2]) / 3.5f, slack = 0.5f * m + 0.5f;
        good += k == 3 && fabsf(run[0] - 1.5f * m) <= 1.3f * slack && fabsf(run[1] - m) <= slack && fabsf(run[2] - m) <= slack;
    }
    return good >= 13;
}

static int find_finders(bitmap *b, finder *f)
{
    int n = 0;
    for (int y = 0; y < b->h && n < MAX_FINDERS; y++) {
        const uint8_t *row = b->px + y * b->w;
        int r[5] = {0}, dark = 0;                       /* the last five runs, the last one open */
        for (int x = 0; x <= b->w && n < MAX_FINDERS; x++) {
            int v = x < b->w ? row[x] & DARK : !dark;
            if (v == dark) { r[4]++; continue; }
            if (dark && r[0] && ratio_ok(r)) {
                int all = r[0] + r[1] + r[2] + r[3] + r[4], mid;
                int cx = x - r[4] - r[3] - (r[2] + 1) / 2;
                if (!(row[cx] & SEEN) && check_down(b, cx, y, 3 * all, &mid)) {
                    int box = r[2] * mid;               /* a square that is turned fills less of it */
                    if (patch(b, cx, y, box * 3 / 2 + 8, &f[n]) && f[n].area * 4 > (float)box && all_around(b, &f[n])) n++;
                }
            }
            memmove(r, r + 1, 4 * sizeof *r);
            r[4] = 1;
            dark = v;
        }
    }
    return n;
}

/* ------------------------------------------------------------------ the perspective */

/* From the grid to the picture. at: the centers of the finders at the top left, top right and bottom
   left, and a fourth place, at (far, far) on the grid. From these, ax ... wy: the place of a grid
   point u, v (0, 0 the first center, 1, 0 the second) is (a + u b + v c) / (1 + u wu + v wv). */
typedef struct {
    spot at[4];
    int size;
    float far;
    float bx, by, cx, cy, wu, wv;
} view;

static int solve(view *v)
{
    const spot *a = v->at;
    float k = (v->far - 3.5f) / (float)(v->size - 7);
    /* k wb (B - D) + k wc (C - D) = (1 - 2k) (D - A) */
    float x1 = k * (a[1].x - a[3].x), y1 = k * (a[1].y - a[3].y);
    float x2 = k * (a[2].x - a[3].x), y2 = k * (a[2].y - a[3].y);
    float x = (1 - 2 * k) * (a[3].x - a[0].x), y = (1 - 2 * k) * (a[3].y - a[0].y);
    float det = x1 * y2 - x2 * y1;
    if (fabsf(det) < 1e-3f) return -1;
    float wb = (x * y2 - x2 * y) / det, wc = (x1 * y - x * y1) / det;
    if (!(wb > 0.2f && wb < 5 && wc > 0.2f && wc < 5 && wb + wc > 1.2f)) return -1;
    v->wu = wb - 1;
    v->wv = wc - 1;
    v->bx = wb * a[1].x - a[0].x;
    v->by = wb * a[1].y - a[0].y;
    v->cx = wc * a[2].x - a[0].x;
    v->cy = wc * a[2].y - a[0].y;
    return 0;
}

static spot place(const view *v, float gx, float gy)
{
    float n = (float)(v->size - 7), s = (gx - 3.5f) / n, t = (gy - 3.5f) / n, w = 1 + s * v->wu + t * v->wv;
    return (spot){ (v->at[0].x + s * v->bx + t * v->cx) / w, (v->at[0].y + s * v->by + t * v->cy) / w };
}

static int dark_at(const bitmap *b, const view *v, float gx, float gy)
{
    spot p = place(v, gx, gy);
    if (!(p.x >= 0 && p.y >= 0 && p.x < (float)b->w && p.y < (float)b->h)) return -1;
    return b->px[(int)p.y * b->w + (int)p.x] & DARK;
}

/* how well the module x, y is seen to be dark (or light): -4..4 */
static int module_fit(const bitmap *b, const view *v, int x, int y, int dark)
{
    int n = 0;
    for (int i = 0; i < 4; i++) {
        int d = dark_at(b, v, (float)x + (i & 1 ? 0.7f : 0.3f), (float)y + (i & 2 ? 0.7f : 0.3f));
        n += d < 0 ? -1 : d == dark ? 1 : -1;
    }
    return n;
}

typedef struct { short x, y; short dark; } known;       /* a module that every code has */

/* The known modules into k: the timing patterns, then the alignment pattern at the bottom right, if
   there is one, then the rest of those and the finders. *timing, *corner: how many in the first two. */
static int list_known(const uint8_t *frame, int size, known *k, int *timing, int *corner)
{
    int n = 0;
    for (int i = 8; i < size - 8; i++) {
        k[n++] = (known){ (short)i, 6, (short)(i % 2 == 0) };
        k[n++] = (known){ 6, (short)i, (short)(i % 2 == 0) };
    }
    *timing = n;
    for (int rest = 0; rest < 2; rest++) {
        for (int y = 0; y < size; y++)
            for (int x = 0; x < size; x++) {
                int fixed = frame[y * size + x], low = x < y ? x : y, high = x < y ? y : x;
                if (!(fixed & CAPK__QR_FIXED) || low == 6) continue;
                if (low < 6 && high >= size - 11 && high < size - 8) continue;       /* the version */
                if (low <= 8 && (x == 8 || y == 8) && (high <= 8 || high >= size - 8)) continue;  /* the format */
                if ((low < size - 9) != rest) continue;
                k[n++] = (known){ (short)x, (short)y, (short)(fixed & 1) };
            }
        if (!rest) *corner = n - *timing;
    }
    return n;
}

/* the same for some of them, by their middles only: for a first look at many places. -1..1 */
static float quick_fit(const bitmap *b, const view *v, const known *k, int n)
{
    enum { ENOUGH = 48 };
    int step = n > ENOUGH ? (n / ENOUGH) | 1 : 1, sum = 0, all = 0;
    for (int i = 0; i < n; i += step, all++)
        sum += dark_at(b, v, (float)k[i].x + 0.5f, (float)k[i].y + 0.5f) == k[i].dark ? 1 : -1;
    return (float)sum / (float)all;
}

static int fit(const bitmap *b, const view *v, const known *k, int n)
{
    int sum = 0;
    for (int i = 0; i < n; i++) sum += module_fit(b, v, k[i].x, k[i].y, k[i].dark);
    return sum;
}

/* how many pixels a module takes at p, towards q: the pattern is 7 across; 0 if it does not look so */
static float module_towards(const bitmap *b, spot p, spot q)
{
    float dx = q.x - p.x, dy = q.y - p.y, len = sqrtf(dx * dx + dy * dy), out = 0;
    dx /= len;
    dy /= len;
    for (int side = -1; side <= 1; side += 2) {
        int runs = 0, was = DARK;
        float d = 0;
        for (; runs < 3 && d < len; d += 0.5f) {
            float x = p.x + (float)side * d * dx, y = p.y + (float)side * d * dy;
            int in = x >= 0 && y >= 0 && x < (float)b->w && y < (float)b->h;
            int v = in ? b->px[(int)y * b->w + (int)x] & DARK : !was;
            if (v != was) { runs++; was = v; }
        }
        if (runs < 3) return 0;
        out += d;
    }
    return out / 7;
}

/* ------------------------------------------------------------------ one code */

static int read_view(const bitmap *b, const view *v, char *text)
{
    uint8_t grid[177 * 177], other[177 * 177];
    int n = v->size;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            int sum = 0;
            for (int i = 0; i < 5; i++) {
                static const float dx[5] = { 0.5f, 0.3f, 0.7f, 0.3f, 0.7f }, dy[5] = { 0.5f, 0.3f, 0.3f, 0.7f, 0.7f };
                sum += (i ? 1 : 3) * (dark_at(b, v, (float)x + dx[i], (float)y + dy[i]) == 1);
            }
            grid[y * n + x] = other[x * n + y] = sum > 3;
        }
    if (qr_read(grid, n, text) >= 0) return 1;
    return qr_read(other, n, text) >= 0;                /* seen in a mirror, or from behind */
}

/* a code whose finders are f[0] (the corner), f[1] and f[2]: 1 if it reads */
static int try_code(const bitmap *b, const finder *const f[3], code *out)
{
    view v = { .at = { { f[0]->x, f[0]->y }, { f[1]->x, f[1]->y }, { f[2]->x, f[2]->y } } };
    float abx = v.at[1].x - v.at[0].x, aby = v.at[1].y - v.at[0].y;
    float acx = v.at[2].x - v.at[0].x, acy = v.at[2].y - v.at[0].y;
    if (abx * acy - aby * acx < 0) {
        spot t = v.at[1];
        v.at[1] = v.at[2];
        v.at[2] = t;
    }
    /* the size: how many modules fit between the centers */
    float n = 0;
    for (int i = 1; i < 3; i++) {
        float m0 = module_towards(b, v.at[0], v.at[i]), m1 = module_towards(b, v.at[i], v.at[0]);
        if (m0 <= 0 || m1 <= 0) return 0;
        n += hypotf(v.at[i].x - v.at[0].x, v.at[i].y - v.at[0].y) / sqrtf(m0 * m1) / 2;
    }
    int guess = (int)((n + 7 - 17) / 4 + 0.5f);
    if (guess < 1) guess = 1;
    int spread = 1 + guess / 8;

    /* Things seen from nearer are larger: the areas tell the perspective, roughly. From there, the
       fourth place and the size that fit the timing patterns best. */
    float wa = powf(f[0]->area, -1 / 3.f), wb = powf(f[1]->area, -1 / 3.f), wc = powf(f[2]->area, -1 / 3.f);
    if (v.at[1].x != f[1]->x || v.at[1].y != f[1]->y) { float t = wb; wb = wc; wc = t; }
    static const int reach[2] = { 8, 4 };
    uint8_t frame[177 * 177];
    known *k = malloc(177 * 177 * sizeof *k);
    if (!k) return 0;
    view best = v;
    float best_fit = -1;
    for (int ver = guess - spread; ver <= guess + spread; ver++) {
        if (ver < 1 || ver > 40) continue;
        int timing, corner;
        v.size = 17 + 4 * ver;
        v.far = (float)v.size - (ver == 1 ? 3.5f : 6.5f);
        capk__qr_frame(frame, ver);
        int all = list_known(frame, v.size, k, &timing, &corner);
        float s = (v.far - 3.5f) / (float)(v.size - 7);
        view here = v;
        float here_fit = -1e9f;
        spot from = {0};
        for (int pass = 0; pass < 3; pass++) {
            /* around no perspective, then the areas'; then more closely around the better one */
            float w1 = pass == 0 ? 1 : wb / wa, w2 = pass == 0 ? 1 : wc / wa, w = 1 + s * (w1 + w2 - 2);
            spot mid = { ((1 - 2 * s) * v.at[0].x + s * w1 * v.at[1].x + s * w2 * v.at[2].x) / w,
                         ((1 - 2 * s) * v.at[0].y + s * w1 * v.at[1].y + s * w2 * v.at[2].y) / w };
            if (pass == 2) mid = here.at[3];
            else if (pass == 1 && hypotf(mid.x - from.x, mid.y - from.y) < 2) continue;
            from = mid;
            float step = (pass == 2 ? 0.25f : 1) / (float)(v.size - 7);
            for (int i = -reach[pass / 2]; i <= reach[pass / 2]; i++)
                for (int j = -reach[pass / 2]; j <= reach[pass / 2]; j++) {
                    float di = (float)i * step, dj = (float)j * step;
                    v.at[3].x = mid.x + di * (v.at[1].x - v.at[0].x) + dj * (v.at[2].x - v.at[0].x);
                    v.at[3].y = mid.y + di * (v.at[1].y - v.at[0].y) + dj * (v.at[2].y - v.at[0].y);
                    if (solve(&v)) continue;
                    /* of those that fit alike, the one nearest to the guess */
                    float got = quick_fit(b, &v, k, timing) - 0.001f * (float)(i * i + j * j);
                    got += quick_fit(b, &v, k + timing + corner, all - timing - corner);
                    if (corner) got += quick_fit(b, &v, k + timing, corner);
                    if (got > here_fit) { here_fit = got; here = v; }
                }
        }
        if (here_fit < 0) continue;
        /* few modules can fit by chance: sizes are compared by all of them */
        here_fit = (float)fit(b, &here, k, all) / (float)(4 * all);
        if (here_fit > best_fit) { best_fit = here_fit; best = here; }
    }
    if (best_fit < 0.2f) { free(k); return 0; }         /* 1 is all of them, 0 is chance */

    /* each place a little this way and that, for as long as more fits */
    int timing, corner, all;
    capk__qr_frame(frame, (best.size - 17) / 4);
    all = list_known(frame, best.size, k, &timing, &corner);
    solve(&best);
    float px = hypotf(best.at[1].x - best.at[0].x, best.at[1].y - best.at[0].y) / (float)(best.size - 7);
    int now = fit(b, &best, k, all), done = 0;
    for (float step = 0.6f; step > 0.05f && !done; step /= 2)
        for (int round = 0; round < 3; round++) {
            int was = now;
            for (int i = 0; i < 16; i++) {
                view t = best;
                float d = (i & 1 ? step : -step) * px;
                if (i & 2) t.at[i / 4].x += d;
                else t.at[i / 4].y += d;
                int got;
                if (solve(&t) || (got = fit(b, &t, k, all)) <= now) continue;
                now = got;
                best = t;
            }
            if (now == was) break;
        }
    if (best.size == 21) {
        /* With no alignment pattern many fourth places fit equally well: the middle of them */
        view t = best;
        float sx = 0, sy = 0;
        int n = 0;
        for (int i = -8; i <= 8; i++)
            for (int j = -8; j <= 8; j++) {
                t.at[3].x = best.at[3].x + (float)i * px / 4;
                t.at[3].y = best.at[3].y + (float)j * px / 4;
                if (solve(&t) || fit(b, &t, k, all) < now) continue;
                sx += t.at[3].x;
                sy += t.at[3].y;
                n++;
            }
        if (n) best.at[3] = (spot){ sx / (float)n, sy / (float)n };
        solve(&best);
    }
    free(k);
    if (now < 2 * all || !read_view(b, &best, out->text)) return 0;
    float far = (float)best.size;
    out->kind = CODE_QR;
    out->at[0] = place(&best, 0, 0);
    out->at[1] = place(&best, far, 0);
    out->at[2] = place(&best, far, far);
    out->at[3] = place(&best, 0, far);
    return 1;
}

/* ------------------------------------------------------------------ all of them */

typedef struct { float score; uint8_t f[3]; } triple;
enum { MAX_TRIPLES = 40 };

/* how far f[a], f[b], f[c] are from two equal sides and a right angle at a: 0 is perfect, -1 not at all */
static float triple_score(const finder *a, const finder *b, const finder *c)
{
    float bx = b->x - a->x, by = b->y - a->y, cx = c->x - a->x, cy = c->y - a->y;
    float lb = hypotf(bx, by), lc = hypotf(cx, cy), m = sqrtf(a->area) / 3;
    if (lb < 10 * m || lc < 10 * m || lb > 200 * m || lc > 200 * m) return -1;
    float turn = fabsf(bx * cx + by * cy) / (lb * lc), sides = lb > lc ? lb / lc : lc / lb;
    float lo = fminf(a->area, fminf(b->area, c->area)), hi = fmaxf(a->area, fmaxf(b->area, c->area));
    if (turn > 0.75f || sides > 2.5f || hi > 4 * lo) return -1;
    return turn + (sides - 1) + (sqrtf(hi / lo) - 1);
}

static int find_qr(const uint8_t *gray, int w, int h, code *out, int max)
{
    bitmap b = { w, h, malloc((size_t)w * h) };
    if (!b.px || threshold(gray, &b)) { free(b.px); return 0; }
    finder f[MAX_FINDERS];
    triple t[MAX_TRIPLES];
    int nf = find_finders(&b, f), nt = 0, n = 0;
    if (nf == MAX_FINDERS) nf = 0;                      /* only noise has so many; it has less at half the size */
    for (int i = 0; i < nf; i++)
        for (int j = 0; j < nf; j++)
            for (int k = j + 1; k < nf; k++) {
                if (i == j || i == k) continue;
                float s = triple_score(&f[i], &f[j], &f[k]);
                if (s < 0 || (nt == MAX_TRIPLES && s >= t[nt - 1].score)) continue;
                int at = nt < MAX_TRIPLES ? nt++ : nt - 1;
                for (; at > 0 && t[at - 1].score > s; at--) t[at] = t[at - 1];
                t[at] = (triple){ s, { (uint8_t)i, (uint8_t)j, (uint8_t)k } };
            }
    uint8_t used[MAX_FINDERS] = {0};
    for (int i = 0; i < nt && n < max; i++) {
        const uint8_t *g = t[i].f;
        if (used[g[0]] || used[g[1]] || used[g[2]]) continue;
        const finder *const three[3] = { &f[g[0]], &f[g[1]], &f[g[2]] };
        if (try_code(&b, three, &out[n])) {
            n++;
            used[g[0]] = used[g[1]] = used[g[2]] = 1;
        }
    }
    free(b.px);
    return n;
}

const char *code_name(int kind)
{
    static const char *const names[] = { "QR CODE", "EAN-13", "EAN-8", "UPC-A", "UPC-E", "CODE 128", "CODE 39" };
    return names[kind];
}

int codes_find(const uint8_t *gray, int w, int h, int negative, code *out, int max)
{
    size_t size = (size_t)w * h;
    int n = 0;
    uint8_t *own = NULL;
    if (negative) {
        if (!(own = calloc(size, 1))) return 0;
        for (size_t i = 0; i < size; i++) own[i] = 255 - gray[i];
        gray = own;
    }
    n = find_qr(gray, w, h, out, max);
    if (!n && w >= 200 && h >= 200) {
        /* Again at half the size: for a code so near, or a picture so noisy or striped (a screen's),
           that what is around a place says too little */
        int hw = w / 2, hh = h / 2;
        uint8_t *half = malloc((size_t)hw * hh);
        for (int y = 0; half && y < hh; y++)
            for (int x = 0; x < hw; x++) {
                const uint8_t *p = gray + 2 * y * w + 2 * x;
                half[y * hw + x] = (uint8_t)((p[0] + p[1] + p[w] + p[w + 1] + 2) / 4);
            }
        if (half) n = find_qr(half, hw, hh, out, max);
        for (int i = 0; i < n; i++)
            for (int k = 0; k < 4; k++) { out[i].at[k].x *= 2; out[i].at[k].y *= 2; }
        free(half);
    }
    if (!negative) n += bars_find(gray, w, h, out + n, max - n);
    free(own);
    return n;
}
