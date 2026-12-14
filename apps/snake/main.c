/* snake: steer a snake to the food on a 17x17 board. It grows with each bite and speeds up;
 * every 5th bite brings a gold bonus for a few seconds, worth 5. Hitting a wall or itself ends
 * the game. Swipe anywhere, or use the pad, the arrow keys or WASD, to turn; tap, the middle of
 * the pad, Space or P pauses. The game and the best score are kept in a file. */
#include "capk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define N 17                        /* the board is N x N cells */
#define CELLS (N * N)
#define MAGIC 0x534e4b31            /* "SNK1" */
#define BONUS_EVERY 5               /* a bonus after every 5th bite */
#define BONUS_MS 6000               /* how long it stays */
#define GRACE_NS 700000000LL        /* after a crash, a swipe does not start a game at once */

enum { READY, RUN, PAUSED, OVER };
enum { UP, RIGHT, DOWN, LEFT };     /* clockwise: (d + 2) % 4 is the opposite */
static const int DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
static const char *const state_name[] = { "ready", "running", "paused", "over" };

typedef struct { int8_t x, y; } cell;

static struct {                     /* the game, kept in snake.dat */
    uint32_t magic;
    int32_t state, score, best, eaten, won;
    int32_t len, grow, dir;
    int32_t nqueue, queue[2];       /* turns asked for and not made yet */
    cell body[CELLS];               /* body[0] is the head */
    cell food, bonus;               /* x < 0: none */
    int32_t bonus_ms;               /* how long the bonus has left */
    uint32_t rng;
} g;

static capk_app *app;
static float acc;                   /* seconds into the current step */
static cell prev_tail;              /* where the tail was before the last step */
static int64_t over_ns;             /* when the game ended */
static int swiping, swiped;         /* a touch that may become a swipe, and if it did */
static float sx, sy;                /* where the swipe started, or last turned */

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static unsigned rnd(unsigned n)
{
    g.rng = g.rng * 1103515245u + 12345u;
    return (g.rng >> 16) % n;
}

static void save(void)
{
    if (capk_save(app, "snake.dat", &g, sizeof g)) LOGE("snake: cannot save");
}

static int same(cell a, cell b) { return a.x == b.x && a.y == b.y; }

/* a free cell at random, for food or the bonus; x < 0 if there is none */
static cell free_cell(void)
{
    uint8_t taken[CELLS] = { 0 };
    for (int i = 0; i < g.len; i++) taken[g.body[i].y * N + g.body[i].x] = 1;
    if (g.food.x >= 0) taken[g.food.y * N + g.food.x] = 1;
    if (g.bonus.x >= 0) taken[g.bonus.y * N + g.bonus.x] = 1;
    unsigned nfree = 0;
    for (int k = 0; k < CELLS; k++) nfree += !taken[k];
    cell c = { -1, -1 };
    if (!nfree) return c;
    unsigned pick = rnd(nfree);
    for (int k = 0; k < CELLS; k++)
        if (!taken[k] && !pick--) { c.x = (int8_t)(k % N); c.y = (int8_t)(k / N); break; }
    return c;
}

/* a snake of 4 on the middle row, heading right, with the first food straight ahead */
static void new_game(void)
{
    int32_t best = g.best;
    uint32_t rng = g.rng;
    memset(&g, 0, sizeof g);
    g.magic = MAGIC;
    g.best = best;
    g.rng = rng;
    g.len = 4;
    g.dir = RIGHT;
    for (int i = 0; i < g.len; i++) g.body[i] = (cell){ (int8_t)(4 - i), N / 2 };
    g.food = (cell){ 12, N / 2 };
    g.bonus = (cell){ -1, -1 };
    g.state = READY;
    prev_tail = g.body[g.len - 1];
    acc = 0;
}

/* seconds per step: faster with each bite */
static float step_time(void)
{
    int ms = 160 - 4 * g.eaten;
    return (ms < 75 ? 75 : ms) / 1000.0f;
}

static void go(void)
{
    LOGI("snake: %s", g.state == PAUSED ? "resumed" : "start");
    g.state = RUN;
    capk_animate(app, 1);
}

static void pause_game(void)
{
    g.state = PAUSED;
    capk_animate(app, 0);
    LOGI("snake: paused");
    save();
}

static void game_over(int won)
{
    g.state = OVER;
    g.won = won;
    if (g.score > g.best) g.best = g.score;
    capk_animate(app, 0);
    capk_vibrate(app, won ? 40 : 120);
    over_ns = now_ns();
    LOGI("snake: over, score %d, best %d", (int)g.score, (int)g.best);
    save();
}

/* over, and long enough ago for a new game */
static int can_restart(void) { return now_ns() - over_ns >= GRACE_NS; }

/* a tap: pause, go on, or start */
static void toggle(void)
{
    if (g.state == RUN) { pause_game(); return; }
    if (g.state == OVER) {
        if (!can_restart()) return;
        new_game();
    }
    go();
}

/* a swipe or an arrow: a turn after the ones waiting (not back into itself); it also starts */
static void turn(int d)
{
    if (g.state == OVER) {
        if (!can_restart()) return;
        new_game();
    }
    int last = g.nqueue ? g.queue[g.nqueue - 1] : g.dir;
    if (d != last && d != (last + 2) % 4 && g.nqueue < 2) g.queue[g.nqueue++] = d;
    if (g.state != RUN) go();
}

static void step(void)
{
    if (g.nqueue) {
        g.dir = g.queue[0];
        g.queue[0] = g.queue[1];
        g.nqueue--;
    }
    cell h = { (int8_t)(g.body[0].x + DX[g.dir]), (int8_t)(g.body[0].y + DY[g.dir]) };
    int ate = same(h, g.food), bonus = g.bonus.x >= 0 && same(h, g.bonus);
    if (ate || bonus) g.grow++;
    /* into a wall, or into the body: the tail's cell is free if the tail moves on */
    int hit = h.x < 0 || h.x >= N || h.y < 0 || h.y >= N;
    for (int i = 0; !hit && i < g.len - (g.grow ? 0 : 1); i++) hit = same(h, g.body[i]);
    if (hit) { game_over(0); return; }
    prev_tail = g.body[g.len - 1];
    if (g.grow) { g.grow--; g.len++; }
    memmove(g.body + 1, g.body, (size_t)(g.len - 1) * sizeof *g.body);
    g.body[0] = h;
    if (bonus) {
        g.score += 5;
        g.bonus.x = -1;
        capk_vibrate(app, 30);
        LOGI("snake: bonus, score %d", (int)g.score);
    }
    if (ate) {
        g.score++;
        g.eaten++;
        g.food.x = -1;
        g.food = free_cell();
        if (g.eaten % BONUS_EVERY == 0 && g.bonus.x < 0) {
            g.bonus = free_cell();
            g.bonus_ms = BONUS_MS;
        }
        capk_vibrate(app, 15);
        LOGI("snake: ate, score %d", (int)g.score);
        if (g.food.x < 0) game_over(1);                 /* no room left: the board is full */
    }
}

/* ------------------------------------------------------------------ layout */

/* the colors, light and dark */
typedef struct { uint32_t bg, tile1, tile2, head, tail, dead, gold, ink, dim, key; } palette;
static const palette light = {
    RGB(238, 240, 232), RGB(222, 228, 214), RGB(214, 222, 205), RGB(90, 180, 60),
    RGB(30, 110, 80), RGB(215, 80, 60), RGB(225, 160, 20), RGB(30, 34, 40), RGB(110, 118, 130),
    RGB(214, 220, 206),
};
static const palette dark = {
    RGB(18, 22, 30), RGB(30, 36, 46), RGB(35, 42, 53), RGB(160, 235, 100),
    RGB(40, 140, 100), RGB(235, 100, 80), RGB(245, 195, 60), RGB(235, 238, 242),
    RGB(120, 130, 145), RGB(40, 48, 60),
};
static const palette *pal = &dark;
#define BG (pal->bg)
#define TILE1 (pal->tile1)
#define TILE2 (pal->tile2)
#define HEAD (pal->head)
#define TAIL (pal->tail)
#define DEAD (pal->dead)
#define FOOD RGB(235, 75, 60)
#define LEAF RGB(90, 185, 70)
#define GOLD (pal->gold)
#define INK (pal->ink)
#define DIM (pal->dim)
#define KEY (pal->key)
#define EYE RGB(18, 22, 30)

typedef struct {
    capk_box bar, theme, board, pad;   /* pad: 3 x 3 keys, of which 5 are used */
    int cell;
} layout;

static layout lay(capk_app *a)
{
    layout L;
    int m = capk_dp(a, 12), bar = capk_dp(a, 32), small = capk_dp(a, 44), big = capk_dp(a, 80);
    capk_box s = capk_safe(a), A = { s.x + m, s.y + m / 2, s.w - 2 * m, s.h - m };
    L.bar = (capk_box){ A.x, A.y, A.w, bar };
    int tw = CAPK_THEME_W * capk_dp(a, 2);                /* the theme button: mid-bar */
    L.theme = (capk_box){ A.x + (A.w - tw) / 2, A.y, tw, bar };
    capk_box R = { A.x, A.y + bar + m / 2, A.w, A.h - bar - m / 2 };  /* board and pad */
    int tall = R.h - R.w >= 3 * small + m, side, key;
    if (tall) {                                        /* the pad below the board */
        side = R.w;
        key = (R.h - side - m) / 3;
    } else {                                           /* the pad beside it */
        side = R.h < R.w - 3 * small - m ? R.h : R.w - 3 * small - m;
        key = (R.w - side - m) / 3;
        if (key > R.h / 3) key = R.h / 3;
    }
    if (key > big) key = big;
    L.cell = side / N;
    side = L.cell * N;
    if (tall) {
        L.board = (capk_box){ R.x + (R.w - side) / 2, R.y, side, side };
        int top = R.y + side + m, h = R.y + R.h - top;
        L.pad = (capk_box){ R.x + (R.w - 3 * key) / 2, top + (h - 3 * key) / 2, 3 * key, 3 * key };
    } else {
        L.board = (capk_box){ R.x, R.y + (R.h - side) / 2, side, side };
        int left = R.x + side + m, w = R.x + R.w - left;
        L.pad = (capk_box){ left + (w - 3 * key) / 2, R.y + (R.h - 3 * key) / 2, 3 * key, 3 * key };
    }
    return L;
}

/* the pad's keys: where each is in the 3 x 3 grid, and its label (for the device test) */
enum { K_UP, K_RIGHT, K_DOWN, K_LEFT, K_MID, NKEYS };       /* K_UP..K_LEFT match the dirs */
static const int key_col[NKEYS] = { 1, 2, 1, 0, 1 }, key_row[NKEYS] = { 0, 1, 2, 1, 1 };
static const char *const key_name[4] = { "UP", "RIGHT", "DOWN", "LEFT" };

static capk_box key_box(capk_app *a, const layout *L, int k)
{
    int s = L->pad.w / 3;
    capk_box b = { L->pad.x + key_col[k] * s, L->pad.y + key_row[k] * s, s, s };
    return capk_inset(b, capk_dp(a, 3));
}

/* ------------------------------------------------------------------ drawing */

static uint32_t mix(uint32_t a, uint32_t b, float t)
{
    uint32_t out = 0xff000000u;
    for (int s = 0; s < 24; s += 8) {
        float x = (float)(a >> s & 255) + ((float)(b >> s & 255) - (float)(a >> s & 255)) * t;
        out |= (uint32_t)(x + 0.5f) << s;
    }
    return out;
}

/* a triangle pointing in direction d, centered at cx, cy, s pixels from the middle to a corner */
static void arrow(capk_canvas *c, int cx, int cy, int s, int d, uint32_t color)
{
    for (int k = 0; k <= s; k++) {                    /* from the tip, rows growing wider */
        int along = -s / 2 + k;
        if (d == UP) capk_rect(c, cx - k, cy + along, 2 * k + 1, 1, color);
        if (d == DOWN) capk_rect(c, cx - k, cy - along, 2 * k + 1, 1, color);
        if (d == LEFT) capk_rect(c, cx + along, cy - k, 1, 2 * k + 1, color);
        if (d == RIGHT) capk_rect(c, cx - along, cy - k, 1, 2 * k + 1, color);
    }
}

static void draw_pad(capk_app *a, capk_canvas *c, const layout *L)
{
    for (int k = 0; k < NKEYS; k++) {
        capk_box b = key_box(a, L, k);
        int cx = b.x + b.w / 2, cy = b.y + b.h / 2, s = b.w / 5;
        const char *label = k < K_MID ? key_name[k] : g.state == RUN ? "PAUSE" : "PLAY";
        capk_button(c, b, 1, KEY, KEY, label);         /* the label is for the test: unseen */
        if (k < K_MID) {
            arrow(c, cx, cy, s, k, INK);
        } else if (g.state == RUN) {                   /* two bars */
            capk_rect(c, cx - s / 2 - s / 4, cy - s / 2, s / 2, s, INK);
            capk_rect(c, cx + s / 4, cy - s / 2, s / 2, s, INK);
        } else {
            arrow(c, cx + s / 6, cy, s, RIGHT, INK);
        }
    }
}

static int center_x(const layout *L, int x) { return L->board.x + x * L->cell + L->cell / 2; }
static int center_y(const layout *L, int y) { return L->board.y + y * L->cell + L->cell / 2; }

static void draw_snake(capk_canvas *c, const layout *L)
{
    float f = g.state == RUN || g.state == PAUSED ? acc / step_time() : 1;
    if (f > 1) f = 1;
    /* the points along it: the head between its last two cells, the body's cells, and the
       tail between where it was and where it goes */
    int px[CELLS + 1], py[CELLS + 1], n = g.len + 1, r = L->cell * 38 / 100;
    cell h0 = g.body[0], h1 = g.body[1], t1 = g.body[g.len - 1];
    px[0] = center_x(L, h1.x) + (int)((float)((h0.x - h1.x) * L->cell) * f);
    py[0] = center_y(L, h1.y) + (int)((float)((h0.y - h1.y) * L->cell) * f);
    for (int i = 1; i < g.len; i++) {
        px[i] = center_x(L, g.body[i].x);
        py[i] = center_y(L, g.body[i].y);
    }
    px[g.len] = center_x(L, prev_tail.x) + (int)((float)((t1.x - prev_tail.x) * L->cell) * f);
    py[g.len] = center_y(L, prev_tail.y) + (int)((float)((t1.y - prev_tail.y) * L->cell) * f);
    for (int i = n - 1; i > 0; i--) {                  /* from the tail, so the head is on top */
        uint32_t color = mix(HEAD, TAIL, (float)i / (float)(n - 1));
        int x0 = px[i] < px[i - 1] ? px[i] : px[i - 1], y0 = py[i] < py[i - 1] ? py[i] : py[i - 1];
        int w = abs(px[i] - px[i - 1]), h = abs(py[i] - py[i - 1]);
        if (w) capk_rect(c, x0, y0 - r, w, 2 * r + 1, color);
        else capk_rect(c, x0 - r, y0, 2 * r + 1, h, color);
        capk_circle(c, px[i], py[i], r, color);
    }
    capk_circle(c, px[0], py[0], r + r / 8, g.state == OVER && !g.won ? DEAD : HEAD);
    /* eyes, looking the way it goes */
    int dx = h0.x - h1.x, dy = h0.y - h1.y, fwd = L->cell / 8, out = L->cell / 5;
    int er = L->cell / 11 > 1 ? L->cell / 11 : 1;
    capk_circle(c, px[0] + dx * fwd - dy * out, py[0] + dy * fwd + dx * out, er, EYE);
    capk_circle(c, px[0] + dx * fwd + dy * out, py[0] + dy * fwd - dx * out, er, EYE);
}

static void draw_board(capk_canvas *c, const layout *L)
{
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++)
            capk_rect(c, L->board.x + x * L->cell, L->board.y + y * L->cell, L->cell, L->cell,
                      (x + y) % 2 ? TILE2 : TILE1);
    if (g.food.x >= 0) {
        int cx = center_x(L, g.food.x), cy = center_y(L, g.food.y), r = L->cell * 32 / 100;
        capk_circle(c, cx, cy + L->cell / 16, r, FOOD);
        capk_rect(c, cx, cy - r - L->cell / 10, L->cell / 7, L->cell / 6, LEAF);
    }
    if (g.bonus.x >= 0) {                              /* it shrinks as its time runs out */
        float left = (float)g.bonus_ms / BONUS_MS;
        int r = (int)((float)L->cell * 0.45f * (0.4f + 0.6f * left));
        capk_circle(c, center_x(L, g.bonus.x), center_y(L, g.bonus.y), r, GOLD);
    }
    draw_snake(c, L);
}

/* lines of text in a band across the board, in the half away from the head */
static void message(capk_canvas *c, const layout *L, const char *const *lines, int n)
{
    int scale = L->cell / 8 > 1 ? L->cell / 8 : 1;
    for (int i = 0; i < n; i++) {
        int s = capk_text_fit(scale, 1, L->board.w - 2 * L->cell, lines[i]);
        if (s < scale) scale = s;
    }
    int line = CAPK_LINE * scale * 3 / 2, h = n * line + line;
    int mid = g.body[0].y >= N / 2 ? L->board.h / 4 : L->board.h * 3 / 4;
    capk_box band = { L->board.x, L->board.y + mid - h / 2, L->board.w, h };
    capk_rect(c, band.x, band.y, band.w, band.h, BG);
    for (int i = 0; i < n; i++) {
        capk_box b = { band.x, band.y + line / 2 + i * line, band.w, line };
        capk_text_center(c, b, scale, i == 0 ? INK : !strcmp(lines[i], "NEW BEST") ? GOLD : DIM,
                         lines[i]);
    }
}

void app_draw(capk_app *a, capk_canvas *c)
{
    if (g.state == RUN) {
        acc += a->dt;
        if (g.bonus.x >= 0 && (g.bonus_ms -= (int32_t)(a->dt * 1000)) <= 0) g.bonus.x = -1;
        while (g.state == RUN && acc >= step_time()) {
            acc -= step_time();
            step();
        }
    }
    pal = a->dark ? &dark : &light;
    layout L = lay(a);
    capk_clear(c, BG);
    capk_theme_button(c, a, L.theme, capk_dp(a, 2), KEY, INK);
    char t[32];
    int s = capk_dp(a, 2.5f);
    snprintf(t, sizeof t, "SCORE %d", (int)g.score);
    capk_text(c, L.bar.x, L.bar.y + (L.bar.h - 7 * s) / 2, s, INK, t);
    snprintf(t, sizeof t, "BEST %d", (int)g.best);
    capk_box best = { L.bar.x, L.bar.y + (L.bar.h - 7 * s) / 2, L.bar.w, L.bar.h };
    capk_text_right(c, best, s, DIM, t);
    draw_board(c, &L);
    if (g.state == READY) {
        const char *m[] = { "SWIPE OR TAP", "TO START" };
        message(c, &L, m, 2);
    } else if (g.state == PAUSED) {
        const char *m[] = { "PAUSED", "TAP TO GO ON" };
        message(c, &L, m, 2);
    } else if (g.state == OVER) {
        int record = g.score > 0 && g.score == g.best;
        const char *m[] = { g.won ? "YOU WIN" : "GAME OVER", record ? "NEW BEST" : "",
                            "TAP TO PLAY AGAIN" };
        message(c, &L, m, 3);
    }
    draw_pad(a, c, &L);
}

/* ------------------------------------------------------------------ input */

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 0;
        switch (AKeyEvent_getKeyCode(e)) {
        case AKEYCODE_DPAD_UP: case AKEYCODE_W: turn(UP); break;
        case AKEYCODE_DPAD_RIGHT: case AKEYCODE_D: turn(RIGHT); break;
        case AKEYCODE_DPAD_DOWN: case AKEYCODE_S: turn(DOWN); break;
        case AKEYCODE_DPAD_LEFT: case AKEYCODE_A: turn(LEFT); break;
        case AKEYCODE_SPACE: case AKEYCODE_P: case AKEYCODE_ENTER: case AKEYCODE_DPAD_CENTER:
            toggle();
            break;
        default: return 0;
        }
        capk_redraw(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    switch (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN: {
        layout L = lay(a);
        swiping = 1;
        swiped = 0;
        sx = x;
        sy = y;
        if (capk_inside(L.theme, x, y)) {
            swiping = 0;
            capk_set_theme(a, a->theme + 1);
        }
        for (int k = 0; k < NKEYS; k++)                /* the pad acts on the touch */
            if (capk_inside(key_box(a, &L, k), x, y)) {
                swiping = 0;
                if (k == K_MID) toggle();
                else turn(k);
            }
        break;
    }
    case AMOTION_EVENT_ACTION_MOVE: {
        float dx = x - sx, dy = y - sy, min = (float)capk_dp(a, 24);
        float ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        if (!swiping || (ax < min && ay < min)) return 1;
        turn(ax > ay ? (dx > 0 ? RIGHT : LEFT) : (dy > 0 ? DOWN : UP));
        swiped = 1;                                    /* a longer swipe can turn again */
        sx = x;
        sy = y;
        break;
    }
    case AMOTION_EVENT_ACTION_UP:
        if (swiping && !swiped) toggle();              /* a tap */
        swiping = 0;
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        swiping = 0;
        break;
    }
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ start */

static void on_life(int resumed)
{
    if (resumed) return;
    if (g.state == RUN) pause_game();
    else save();
}

static int in_board(cell c) { return c.x >= 0 && c.x < N && c.y >= 0 && c.y < N; }

/* what the file held makes a game */
static int valid(void)
{
    if (g.magic != MAGIC || g.state < READY || g.state > OVER || g.len < 2 || g.len > CELLS
        || g.dir < UP || g.dir > LEFT || g.nqueue < 0 || g.nqueue > 2 || g.grow < 0
        || g.score < 0 || g.best < 0 || g.eaten < 0 || (g.food.x >= 0 && !in_board(g.food))
        || (g.bonus.x >= 0 && !in_board(g.bonus)))
        return 0;
    for (int i = 0; i < g.nqueue; i++)
        if (g.queue[i] < UP || g.queue[i] > LEFT) return 0;
    for (int i = 0; i < g.len; i++)
        if (!in_board(g.body[i])) return 0;
    return 1;
}

void app_init(capk_app *a)
{
    app = a;
    capk_on_lifecycle(on_life);
    capk_load_into(a, "snake.dat", &g, sizeof g);           /* checked below */
    if (!valid()) {
        memset(&g, 0, sizeof g);
        new_game();
    }
    if (!g.rng) g.rng = (uint32_t)now_ns();
    if (g.state == RUN) g.state = PAUSED;          /* it was killed while running */
    prev_tail = g.body[g.len - 1];
    LOGI("snake: %s, score %d, best %d", state_name[g.state], (int)g.score, (int)g.best);
}
