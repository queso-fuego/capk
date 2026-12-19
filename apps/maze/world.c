/* maze's levels and its marble: see world.h */
#include "world.h"
#include <math.h>
#include <string.h>

const int side_x[4] = { 1, 0, -1, 0 }, side_y[4] = { 0, 1, 0, -1 };

/* ------------------------------------------------------------------ levels */

static unsigned rnd(uint32_t *s, unsigned n)                /* 0..n - 1 (xorshift) */
{
    *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5;
    return (*s >> 4) % n;
}

static int in(const maze *m, int x, int y) { return x >= 0 && y >= 0 && x < m->w && y < m->h; }

/* how many cells away from x, y each one is; returns the farthest, as y * MAX_W + x */
static int measure(const maze *m, int x, int y, int far[MAX_H][MAX_W])
{
    int queue[MAX_W * MAX_H], n = 0, i = 0;
    memset(far, -1, sizeof(int) * MAX_H * MAX_W);
    far[y][x] = 0;
    queue[n++] = y * MAX_W + x;
    for (; i < n; i++) {
        x = queue[i] % MAX_W; y = queue[i] / MAX_W;
        for (int s = 0; s < 4; s++) {
            int tx = x + side_x[s], ty = y + side_y[s];
            if (!(m->open[y][x] >> s & 1) || far[ty][tx] >= 0) continue;
            far[ty][tx] = far[y][x] + 1;
            queue[n++] = ty * MAX_W + tx;
        }
    }
    return queue[n - 1];
}

int maze_way(const maze *m, uint8_t *sides)
{
    int far[MAX_H][MAX_W], x = m->sx, y = m->sy, n = 0;
    measure(m, m->gx, m->gy, far);
    while (far[y][x] > 0)
        for (int s = 0; s < 4; s++)
            if (m->open[y][x] >> s & 1 && far[y + side_y[s]][x + side_x[s]] < far[y][x]) {
                sides[n++] = (uint8_t)s;
                x += side_x[s]; y += side_y[s];
                break;
            }
    return n;
}

/* A hole in up to n of the cells of one kind: the ends of blind alleys, where it is in the middle,
   or straight pieces, where it is against one wall and the marble gets past along the other. Never
   next to the start, nor two side by side. */
static void dig(maze *m, uint32_t *seed, int n, int straight, int far[MAX_H][MAX_W])
{
    int cell[MAX_W * MAX_H], k = 0;
    for (int y = 0; y < m->h; y++)
        for (int x = 0; x < m->w; x++) {
            int o = m->open[y][x], level = o == (1 << RIGHT | 1 << LEFT), upright = o == (1 << UP | 1 << DOWN);
            if (far[y][x] < 2 || (x == m->gx && y == m->gy)) continue;
            if (straight ? level || upright : !(o & (o - 1))) cell[k++] = y * MAX_W + x;
        }
    while (n > 0 && k > 0) {
        int i = (int)rnd(seed, (unsigned)k), x = cell[i] % MAX_W, y = cell[i] / MAX_W, near = 0;
        cell[i] = cell[--k];
        for (int s = 0; s < 4; s++) {
            int tx = x + side_x[s], ty = y + side_y[s];
            near |= m->open[y][x] >> s & 1 && in(m, tx, ty) && m->hole[ty][tx].r > 0;
        }
        if (near) continue;
        hole *h = &m->hole[y][x];
        *h = (hole){ (float)x + 0.5f, (float)y + 0.5f, straight ? 0.24f : 0.27f };
        if (straight) {
            float off = 0.5f - WALL - h->r;
            if (rnd(seed, 2)) off = -off;
            if (m->open[y][x] >> UP & 1) h->x += off; else h->y += off;
        }
        m->holes++;
        n--;
    }
}

void maze_make(maze *m, int level)
{
    static const struct { int from, w, h; } sizes[] = {
        { 25, 9, 15 }, { 13, 8, 13 }, { 7, 7, 12 }, { 4, 6, 10 }, { 2, 5, 8 }, { 1, 4, 6 },
    };
    int i = 0, live[MAX_W * MAX_H], n = 0;
    uint32_t seed = (uint32_t)level * 2654435761u ^ 0x6d617a65u;
    memset(m, 0, sizeof *m);
    m->level = level;
    while (level < sizes[i].from) i++;
    m->w = sizes[i].w;
    m->h = sizes[i].h;
    m->sx = 0;
    m->sy = m->h - 1;

    /* From the start on, go to a cell not seen yet, through its wall: mostly from the newest cell,
       which gives long ways, at times from another, which gives blind alleys. */
    live[n++] = m->sy * MAX_W + m->sx;
    while (n) {
        int k = rnd(&seed, 4) ? n - 1 : (int)rnd(&seed, (unsigned)n), x = live[k] % MAX_W, y = live[k] / MAX_W;
        int s = (int)rnd(&seed, 4), tries = 0;
        for (; tries < 4; tries++, s = (s + 1) % 4)
            if (in(m, x + side_x[s], y + side_y[s]) && !m->open[y + side_y[s]][x + side_x[s]]) break;
        if (tries == 4) {
            memmove(live + k, live + k + 1, sizeof *live * (size_t)(--n - k));
            continue;
        }
        m->open[y][x] |= (uint8_t)(1 << s);
        x += side_x[s]; y += side_y[s];
        m->open[y][x] |= (uint8_t)(1 << (s + 2) % 4);
        live[n++] = y * MAX_W + x;
    }

    int far[MAX_H][MAX_W], last = measure(m, m->sx, m->sy, far);
    m->gx = last % MAX_W;
    m->gy = last / MAX_W;
    if (level >= 2) dig(m, &seed, level - 1, 0, far);
    if (level >= 4) dig(m, &seed, level / 2 < 14 ? level / 2 : 14, 1, far);

    float w = (float)m->w, h = (float)m->h;
    m->walls[0] = (wall){ -RIM, -RIM, WALL, h + RIM };
    m->walls[1] = (wall){ w - WALL, -RIM, w + RIM, h + RIM };
    m->walls[2] = (wall){ -RIM, -RIM, w + RIM, WALL };
    m->walls[3] = (wall){ -RIM, h - WALL, w + RIM, h + RIM };
    m->nwalls = 4;
    /* those inside, each as long as it goes on */
    for (int x = 0; x < m->w - 1; x++)
        for (int y = 0, from = -1; y <= m->h; y++) {
            int is = y < m->h && !(m->open[y][x] >> RIGHT & 1);
            if (is && from < 0) from = y;
            if (is || from < 0) continue;
            m->walls[m->nwalls++] = (wall){ (float)(x + 1) - WALL, (float)from - WALL, (float)(x + 1) + WALL, (float)y + WALL };
            from = -1;
        }
    for (int y = 0; y < m->h - 1; y++)
        for (int x = 0, from = -1; x <= m->w; x++) {
            int is = x < m->w && !(m->open[y][x] >> UP & 1);
            if (is && from < 0) from = x;
            if (is || from < 0) continue;
            m->walls[m->nwalls++] = (wall){ (float)from - WALL, (float)(y + 1) - WALL, (float)x + WALL, (float)(y + 1) + WALL };
            from = -1;
        }
}

static float wall_distance(const wall *w, float x, float y)
{
    float dx = fmaxf(w->x0 - x, x - w->x1), dy = fmaxf(w->y0 - y, y - w->y1);
    if (dx > 0 && dy > 0) return sqrtf(dx * dx + dy * dy);
    return fmaxf(dx, dy);
}

float maze_distance(const maze *m, float x, float y)
{
    float least = 1e9f;
    for (int i = 0; i < m->nwalls; i++) least = fminf(least, wall_distance(&m->walls[i], x, y));
    return least;
}

/* ------------------------------------------------------------------ the marble */

void marble_start(const maze *m, marble *b)
{
    memset(b, 0, sizeof *b);
    b->x = (float)m->sx + 0.5f;
    b->y = (float)m->sy + 0.5f;
    b->z = RADIUS;
    b->turn[0] = b->turn[4] = b->turn[8] = 1;
}

/* as it rolls over dx, dy without slipping */
static void roll(marble *b, float dx, float dy)
{
    float d = sqrtf(dx * dx + dy * dy);
    if (d < 1e-7f) return;
    float x = -dy / d, y = dx / d, s = sinf(d / RADIUS), c = cosf(d / RADIUS), k = 1 - c;     /* around x, y, 0 */
    float r[9] = { x * x * k + c, x * y * k, -y * s,  x * y * k, y * y * k + c, x * s,  y * s, -x * s, c };
    for (int i = 0; i < 9; i += 3) {
        float *t = b->turn + i, v[3] = { t[0], t[1], t[2] };
        for (int j = 0; j < 3; j++) t[j] = r[j] * v[0] + r[3 + j] * v[1] + r[6 + j] * v[2];
    }
    /* the errors of many steps: the columns back to length 1 and at right angles */
    float *t = b->turn, l = 1 / sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    for (int i = 0; i < 3; i++) t[i] *= l;
    float p = t[0] * t[3] + t[1] * t[4] + t[2] * t[5];
    for (int i = 0; i < 3; i++) t[3 + i] -= p * t[i];
    l = 1 / sqrtf(t[3] * t[3] + t[4] * t[4] + t[5] * t[5]);
    for (int i = 3; i < 6; i++) t[i] *= l;
    t[6] = t[1] * t[5] - t[2] * t[4];
    t[7] = t[2] * t[3] - t[0] * t[5];
    t[8] = t[0] * t[4] - t[1] * t[3];
}

/* out of the walls it has got into, the deepest first, and back from them */
static void bounce(const maze *m, marble *b)
{
    for (int tries = 0; tries < 4; tries++) {
        float least = RADIUS, nx = 0, ny = 0;
        for (int i = 0; i < m->nwalls; i++) {
            const wall *w = &m->walls[i];
            float dx = b->x - fminf(fmaxf(b->x, w->x0), w->x1), dy = b->y - fminf(fmaxf(b->y, w->y0), w->y1);
            float d = sqrtf(dx * dx + dy * dy);
            if (d < least && d > 0) { least = d; nx = dx / d; ny = dy / d; }
        }
        if (least >= RADIUS) return;
        b->x += nx * (RADIUS - least);
        b->y += ny * (RADIUS - least);
        float into = -(b->vx * nx + b->vy * ny);
        if (into <= 0) continue;
        if (into > b->hit) b->hit = into;
        into *= into > 0.6f ? 1.35f : 1;                    /* a slow one stays at the wall */
        b->vx += nx * into;
        b->vy += ny * into;
    }
}

static void become(marble *b, int state) { b->state = state; b->since = 0; }

void marble_step(const maze *m, marble *b, float lean_x, float lean_y)
{
    const float dt = STEP, fastest = 11;                    /* a quarter of its radius in a step */
    b->since += dt;
    if (b->state == ROLLING) {
        float ax = PULL * sinf(lean_x), ay = PULL * sinf(lean_y), slow = expf(-0.8f * dt), v;
        b->vx = (b->vx + ax * dt) * slow;
        b->vy = (b->vy + ay * dt) * slow;
        v = sqrtf(b->vx * b->vx + b->vy * b->vy);
        /* the floor holds it a little: it lies still on a board that is all but level */
        float keep = v > fastest ? fastest / v : v > 0.4f * dt ? 1 - 0.4f * dt / v : 0;
        b->vx *= keep;
        b->vy *= keep;
        float x = b->x, y = b->y;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        bounce(m, b);
        roll(b, b->x - x, b->y - y);
        int cx = (int)b->x, cy = (int)b->y;
        if (!in(m, cx, cy)) { marble_start(m, b); return; }         /* cannot happen; but if it does */
        const hole *h = &m->hole[cy][cx];
        if (hypotf(b->x - h->x, b->y - h->y) < h->r) {
            b->cx = cx; b->cy = cy;
            become(b, FALLING);
        } else if (cx == m->gx && cy == m->gy && hypotf(b->x - (float)cx - 0.5f, b->y - (float)cy - 0.5f) < CUP)
            become(b, HOME);
        return;
    }
    float x = b->x, y = b->y;
    if (b->state == FALLING) {
        const hole *h = &m->hole[b->cy][b->cx];
        b->vz -= 22 * dt;
        b->z += b->vz * dt;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        /* over the edge, and then between the sides */
        float deep = (RADIUS - b->z) / RADIUS, room = h->r - RADIUS, dx = b->x - h->x, dy = b->y - h->y;
        if (deep < 1) room += RADIUS * (1 - deep);
        float d = hypotf(dx, dy);
        if (d > room) {
            float out = (b->vx * dx + b->vy * dy) / d;
            b->x = h->x + dx * room / d;
            b->y = h->y + dy * room / d;
            if (out > 0) { b->vx -= 1.5f * out * dx / d; b->vy -= 1.5f * out * dy / d; }
        }
    } else {                                                /* it swings to the middle of the cup */
        float dx = b->x - (float)m->gx - 0.5f, dy = b->y - (float)m->gy - 0.5f, slow = expf(-7 * dt);
        b->vx = (b->vx - 160 * dx * dt) * slow;
        b->vy = (b->vy - 160 * dy * dt) * slow;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        b->z += (RADIUS - CUP_DEEP - b->z) * (1 - expf(-14 * dt));
    }
    roll(b, b->x - x, b->y - y);
}
