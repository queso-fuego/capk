/* bounce: vsync-driven animation demo for capk_animate().
 * Balls fall under gravity and bounce off the walls. Tap to spawn a ball,
 * drag-and-release to fling one. Tap the top bar to pause/resume the loop.
 * Shows FPS and the time app_draw itself takes (software rendering cost). */
#include "capk.h"
#include <math.h>
#include <stdio.h>
#include <time.h>

#define MAX_BALLS 64

typedef struct { float x, y, vx, vy, r; uint32_t color; } ball;

static struct {                        /* survives a restart: see capk_keep */
    ball balls[MAX_BALLS];
    int nballs;
    unsigned rng;
} kept = { .rng = 12345 };
static float fx0, fy0, fx1, fy1;   /* current fling gesture */
static int dragging;
static int64_t fps_t0; static int fps_frames; static float fps; static float draw_ms;

/* under the bar, on the right */
static capk_box theme_box(capk_app *a)
{
    int s = a->width / 120 > 2 ? a->width / 120 : 2, ts = s * 2 / 3 > 2 ? s * 2 / 3 : 2;
    capk_box safe = capk_safe(a);
    capk_box b = { safe.x + safe.w - CAPK_THEME_W * ts - 4 * s, a->safe_top + 22 * s,
                   CAPK_THEME_W * ts, 12 * ts };
    return b;
}

static unsigned rnd(void) { kept.rng = kept.rng * 1103515245u + 12345u; return kept.rng >> 16; }

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void spawn(capk_app *a, float x, float y, float vx, float vy)
{
    if (kept.nballs == MAX_BALLS) {        /* recycle the oldest */
        for (int i = 1; i < MAX_BALLS; i++) kept.balls[i - 1] = kept.balls[i];
        kept.nballs--;
    }
    float unit = a->dpi / 160.0f;
    ball *b = &kept.balls[kept.nballs++];
    b->x = x; b->y = y; b->vx = vx; b->vy = vy;
    b->r = (12 + rnd() % 20) * unit;
    b->color = RGB(80 + rnd() % 176, 80 + rnd() % 176, 80 + rnd() % 176);
}

void app_init(capk_app *a)
{
    LOGI("bounce: init%s", capk_keep(a, &kept, sizeof kept) ? ", restarted" : "");
    if (kept.nballs < 0 || kept.nballs > MAX_BALLS) kept.nballs = 0;
    capk_animate(a, 1);
}

static void step(capk_app *a, float dt, int w, int h)
{
    float unit = a->dpi / 160.0f;
    float g = 1500 * unit;                 /* px/s^2 */
    int top = a->safe_top, bottom = h - a->safe_bottom;
    for (int i = 0; i < kept.nballs; i++) {
        ball *b = &kept.balls[i];
        b->vy += g * dt;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        if (b->x < b->r)           { b->x = b->r;           b->vx = fabsf(b->vx) * 0.9f; }
        if (b->x > w - b->r)       { b->x = w - b->r;       b->vx = -fabsf(b->vx) * 0.9f; }
        if (b->y < top + b->r)     { b->y = top + b->r;     b->vy = fabsf(b->vy) * 0.9f; }
        if (b->y > bottom - b->r) {
            b->y = bottom - b->r;
            b->vy = -fabsf(b->vy) * 0.8f;
            b->vx *= 0.98f;                /* floor friction */
        }
    }
}

void app_draw(capk_app *a, capk_canvas *c)
{
    int64_t t0 = now_ns();
    int s = c->w / 120; if (s < 2) s = 2;
    int bar = a->safe_top + 18 * s;
    char line[64];

    if (!kept.nballs)                      /* first frame: we know the size now */
        for (int i = 0; i < 6; i++)
            spawn(a, c->w * (i + 1) / 7.0f, c->h / 3.0f, (float)((int)(rnd() % 800) - 400), 0);
    if (a->animating) step(a, a->dt, c->w, c->h);

    uint32_t ink = a->dark ? RGB(255, 255, 255) : RGB(30, 34, 50);
    capk_clear(c, a->dark ? RGB(12, 14, 24) : RGB(240, 242, 248));
    uint32_t floor = a->dark ? RGB(60, 70, 100) : RGB(170, 178, 200);
    capk_rect(c, 0, c->h - a->safe_bottom, c->w, 2, floor);
    for (int i = 0; i < kept.nballs; i++) {
        const ball *b = &kept.balls[i];
        uint32_t k = b->color;                 /* on light, a quarter darker: pale balls show */
        if (!a->dark) k = RGB((k & 255) * 3 / 4, (k >> 8 & 255) * 3 / 4, (k >> 16 & 255) * 3 / 4);
        capk_circle(c, (int)b->x, (int)b->y, (int)b->r, k);
    }
    if (dragging)
        capk_line(c, (int)fx0, (int)fy0, (int)fx1, (int)fy1, s, ink);
    capk_theme_button(c, a, theme_box(a), theme_box(a).h / 12,
                      a->dark ? RGB(40, 46, 70) : RGB(214, 220, 236), ink);

    int under = a->dark ? 0 : a->safe_top;    /* light: the status bar's dark icons on bg */
    capk_rect(c, 0, under, c->w, bar - under, a->animating ? RGB(40, 130, 90) : RGB(130, 60, 40));
    snprintf(line, sizeof line, "%s %2.0f FPS  DRAW %.1f MS  BALLS %d",
             a->animating ? "RUN" : "PAUSED", fps, draw_ms, kept.nballs);
    capk_box safe = capk_safe(a);
    int fs = capk_text_fit(s, 1, safe.w - 8 * s, line);
    capk_text(c, safe.x + 4 * s, safe.y + 5 * s, fs, RGB(255, 255, 255), line);

    /* stats: averaged over ~0.5 s */
    float ms = (float)(now_ns() - t0) * 1e-6f;
    draw_ms = draw_ms ? draw_ms * 0.9f + ms * 0.1f : ms;
    fps_frames++;
    if (!fps_t0) fps_t0 = a->frame_ns;
    if (a->frame_ns - fps_t0 >= 500000000) {
        fps = fps_frames * 1e9f / (float)(a->frame_ns - fps_t0);
        fps_frames = 0;
        fps_t0 = a->frame_ns;
    }
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    int s = a->width / 120; if (s < 2) s = 2;
    int bar = a->safe_top + 18 * s;

    if (action == AMOTION_EVENT_ACTION_DOWN) {
        if (capk_inside(theme_box(a), x, y)) {
            capk_set_theme(a, a->theme + 1);
            return 1;
        }
        if (y < bar) {                     /* tap the bar: toggle the loop */
            capk_animate(a, !a->animating);
            fps = 0; fps_frames = 0; fps_t0 = 0;
            capk_redraw(a);
            return 1;
        }
        dragging = 1; fx0 = fx1 = x; fy0 = fy1 = y;
    } else if (action == AMOTION_EVENT_ACTION_MOVE && dragging) {
        fx1 = x; fy1 = y;
    } else if ((action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) && dragging) {
        dragging = 0;
        if (action == AMOTION_EVENT_ACTION_UP)  /* fling: velocity from drag vector */
            spawn(a, fx0, fy0, (fx0 - x) * 4, (fy0 - y) * 4);
    }
    if (!a->animating) capk_redraw(a);
    return 1;
}
