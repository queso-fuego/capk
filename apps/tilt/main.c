/* tilt: marbles that roll toward the low side of the phone (capk_sensor_start with the
 * accelerometer). They bounce off the walls and off each other. Tap to add a marble.
 * Without an accelerometer (Waydroid has none), drag a finger away from the middle of the
 * screen to tilt the board that way; it levels again when you let go. */
#include "capk.h"
#include <math.h>
#include <stdio.h>

#define MAX_MARBLES 40

typedef struct { float x, y, vx, vy, r; uint32_t color; } marble;
static marble m[MAX_MARBLES];
static int n;
static unsigned rng = 2024;

static int have_sensor;
static float tilt_x, tilt_y;           /* the board's slope as gravity along the screen, m/s^2 */
static float raw_x, raw_y, raw_z;      /* last accelerometer reading, for the status line */

/* touch: a tap adds a marble; without a sensor, a drag tilts */
static int touching, dragging, touch_id;
static float down_x, down_y, touch_x, touch_y;
static int64_t down_ns;

static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 16; }
static float dp(capk_app *a) { return (float)a->dpi / 160; }

/* ------------------------------------------------------------------ layout */

static int bar_h(capk_app *a) { return (int)(52 * dp(a)); }
static int top(capk_app *a) { return a->safe_top + bar_h(a); }
static int bottom(capk_app *a) { return a->height - a->safe_bottom; }
static int scale(capk_app *a) { int s = (int)(2.5f * dp(a)); return s > 1 ? s : 1; }

typedef struct { int x, y, w, h; } box;
static box clear_box(capk_app *a)
{
    int m8 = (int)(8 * dp(a)), w = capk_text_width(scale(a), "CLEAR") + 2 * m8;
    box b = { a->width - w - m8, a->safe_top + m8, w, bar_h(a) - 2 * m8 };
    return b;
}

/* ------------------------------------------------------------------ marbles */

static void add(capk_app *a, float x, float y)
{
    if (n == MAX_MARBLES) {             /* recycle the oldest */
        for (int i = 1; i < n; i++) m[i - 1] = m[i];
        n--;
    }
    static const uint32_t colors[] = {
        RGB(230, 70, 60), RGB(250, 170, 40), RGB(240, 220, 70), RGB(80, 190, 90),
        RGB(60, 150, 230), RGB(150, 90, 210), RGB(235, 235, 235)
    };
    marble *k = &m[n++];
    k->r = (14 + rnd() % 10) * dp(a);
    k->x = x; k->y = y; k->vx = k->vy = 0;
    k->color = colors[rnd() % (sizeof colors / sizeof *colors)];
}

static void step(capk_app *a, float dt)
{
    /* 9.8 m/s^2 of slope -> about 2500 dp/s^2: a full tilt crosses the screen in under 1 s */
    const float accel = 250 * dp(a), drag = expf(-0.7f * dt), wall_bounce = 0.45f, bounce = 0.8f;
    float x0 = 0, x1 = (float)a->width, y0 = (float)top(a), y1 = (float)bottom(a);
    for (int i = 0; i < n; i++) {
        marble *k = &m[i];
        k->vx = (k->vx + tilt_x * accel * dt) * drag;
        k->vy = (k->vy + tilt_y * accel * dt) * drag;
        k->x += k->vx * dt;
        k->y += k->vy * dt;
        if (k->x < x0 + k->r) { k->x = x0 + k->r; k->vx = fabsf(k->vx) * wall_bounce; }
        if (k->x > x1 - k->r) { k->x = x1 - k->r; k->vx = -fabsf(k->vx) * wall_bounce; }
        if (k->y < y0 + k->r) { k->y = y0 + k->r; k->vy = fabsf(k->vy) * wall_bounce; }
        if (k->y > y1 - k->r) { k->y = y1 - k->r; k->vy = -fabsf(k->vy) * wall_bounce; }
    }
    /* marble against marble: push apart, then exchange momentum along the line between them
       (mass proportional to area) */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            marble *p = &m[i], *q = &m[j];
            float dx = q->x - p->x, dy = q->y - p->y, d2 = dx * dx + dy * dy, rr = p->r + q->r;
            if (d2 >= rr * rr || d2 == 0) continue;
            float d = sqrtf(d2), nx = dx / d, ny = dy / d;
            float mp = p->r * p->r, mq = q->r * q->r, overlap = rr - d;
            p->x -= nx * overlap * mq / (mp + mq);
            p->y -= ny * overlap * mq / (mp + mq);
            q->x += nx * overlap * mp / (mp + mq);
            q->y += ny * overlap * mp / (mp + mq);
            float vn = (q->vx - p->vx) * nx + (q->vy - p->vy) * ny;
            if (vn >= 0) continue;                  /* already moving apart */
            float imp = -(1 + bounce) * vn / (1 / mp + 1 / mq);
            p->vx -= imp / mp * nx; p->vy -= imp / mp * ny;
            q->vx += imp / mq * nx; q->vy += imp / mq * ny;
        }
}

/* ------------------------------------------------------------------ sensor */

static void on_accel(capk_app *a, const ASensorEvent *e)
{
    (void)a;
    raw_x = e->u.vector.x; raw_y = e->u.vector.y; raw_z = e->u.vector.z;
    /* the reading points away from gravity, in device axes (x right, y up the screen):
       gravity along the screen is (-x, +y) with screen y pointing down. Low-pass it. */
    tilt_x += 0.25f * (-raw_x - tilt_x);
    tilt_y += 0.25f * (raw_y - tilt_y);
}

void app_init(capk_app *a)
{
    have_sensor = capk_sensor_start(a, ASENSOR_TYPE_ACCELEROMETER, 1000000 / 60, on_accel) == 0;
    tilt_x = tilt_y = 0;
    capk_animate(a, 1);
}

/* ------------------------------------------------------------------ draw */

static void draw_marble(capk_canvas *c, const marble *k)
{
    uint32_t col = k->color;
    unsigned r = col & 0xff, g = col >> 8 & 0xff, b = col >> 16 & 0xff;
    capk_circle(c, (int)k->x, (int)k->y, (int)k->r, RGB(r * 3 / 5, g * 3 / 5, b * 3 / 5));
    float o = k->r * 0.08f;
    capk_circle(c, (int)(k->x - o), (int)(k->y - o), (int)(k->r * 0.86f), col);
    capk_circle(c, (int)(k->x - k->r * 0.35f), (int)(k->y - k->r * 0.35f), (int)(k->r * 0.25f),
                RGB(r + (255 - r) * 3 / 4, g + (255 - g) * 3 / 4, b + (255 - b) * 3 / 4));
}

void app_draw(capk_app *a, capk_canvas *c)
{
    static int seeded;
    if (!seeded) {                                     /* a first handful, in the middle */
        seeded = 1;
        for (int i = 0; i < 8; i++)
            add(a, c->w / 2.0f + (float)(i % 4 - 1.5f) * 60 * dp(a),
                (top(a) + bottom(a)) / 2.0f + (float)(i / 4 - 0.5f) * 60 * dp(a));
    }
    float dt = a->dt;
    for (int s = 0; s < 4; s++) step(a, dt / 4);      /* substeps keep fast marbles stable */

    capk_clear(c, RGB(34, 52, 44));
    int s = scale(a), m8 = (int)(8 * dp(a));
    capk_rect(c, 0, 0, c->w, top(a), RGB(22, 30, 26));
    char line[96];
    if (have_sensor)
        snprintf(line, sizeof line, "X %5.1f  Y %5.1f  Z %5.1f", raw_x, raw_y, raw_z);
    else
        snprintf(line, sizeof line, "NO SENSOR: DRAG TO TILT");
    capk_text(c, m8, a->safe_top + (bar_h(a) - 7 * s) / 2, s, RGB(170, 200, 180), line);
    box b = clear_box(a);
    capk_rect(c, b.x, b.y, b.w, b.h, RGB(60, 80, 70));
    capk_text(c, b.x + m8, b.y + (b.h - 7 * s) / 2, s, RGB(230, 240, 235), "CLEAR");

    if (!have_sensor && dragging) {                    /* show the drag that tilts the board */
        int cx = c->w / 2, cy = (top(a) + bottom(a)) / 2, th = (int)(3 * dp(a));
        capk_line(c, cx, cy, (int)touch_x, (int)touch_y, th > 0 ? th : 1, RGB(70, 100, 85));
        capk_circle(c, cx, cy, (int)(6 * dp(a)), RGB(70, 100, 85));
    }
    for (int i = 0; i < n; i++) draw_marble(c, &m[i]);
    if (!n) {
        const char *hint = "TAP TO ADD A MARBLE";
        capk_text(c, (c->w - capk_text_width(s, hint)) / 2, (top(a) + bottom(a)) / 2, s,
                  RGB(120, 150, 130), hint);
    }
}

/* ------------------------------------------------------------------ input */

static void set_drag_tilt(capk_app *a)
{
    float cx = a->width / 2.0f, cy = (top(a) + bottom(a)) / 2.0f;
    float range = (a->width < bottom(a) - top(a) ? a->width : bottom(a) - top(a)) / 2.0f;
    float dx = (touch_x - cx) / range, dy = (touch_y - cy) / range, len = sqrtf(dx * dx + dy * dy);
    if (len > 1) { dx /= len; dy /= len; }
    tilt_x = dx * ASENSOR_STANDARD_GRAVITY;
    tilt_y = dy * ASENSOR_STANDARD_GRAVITY;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t action = AMotionEvent_getAction(e);
    size_t idx = (size_t)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK)
                 >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    float x = AMotionEvent_getX(e, idx), y = AMotionEvent_getY(e, idx);
    switch (action & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN: {
        box b = clear_box(a);
        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) { n = 0; break; }
        if (y < top(a)) break;
        if (have_sensor) { add(a, x, y); break; }
        touching = 1; dragging = 0;
        touch_id = AMotionEvent_getPointerId(e, idx);
        down_x = touch_x = x; down_y = touch_y = y;
        down_ns = AMotionEvent_getEventTime(e);
        break;
    }
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
        if (have_sensor && y >= top(a)) add(a, x, y);
        break;
    case AMOTION_EVENT_ACTION_MOVE:
        for (size_t p = 0; touching && p < AMotionEvent_getPointerCount(e); p++) {
            if (AMotionEvent_getPointerId(e, p) != touch_id) continue;
            touch_x = AMotionEvent_getX(e, p);
            touch_y = AMotionEvent_getY(e, p);
            if (hypotf(touch_x - down_x, touch_y - down_y) > 12 * dp(a)) dragging = 1;
            if (dragging) set_drag_tilt(a);
        }
        break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_CANCEL:
        /* a short touch that did not move is a tap: add a marble */
        if (touching && !dragging && (action & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_UP
            && AMotionEvent_getEventTime(e) - down_ns < 400000000)
            add(a, down_x, down_y);
        if (!have_sensor) tilt_x = tilt_y = 0;          /* let go: the board is level */
        touching = dragging = 0;
        break;
    default:
        return 0;
    }
    return 1;
}
