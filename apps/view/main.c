/* view: an image viewer. Four pictures in the APK's assets, one in each format every Android
 * decodes (JPEG, PNG, WebP, GIF), opened with capk_anim_open, which also plays the animated GIF,
 * and drawn by capk_image_draw over a checkerboard that shows through where they are
 * see-through. An image starts fitted to the
 * screen; two fingers, a double tap, a mouse wheel or + and - zoom it, and a drag moves it.
 * PREV and NEXT, a swipe while it fits, or the arrow keys go to another. */
#include "capk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static const struct { const char *file, *format; } images[] = {
    { "mandelbrot.jpg", "JPEG" }, { "bubbles.png", "PNG" }, { "aurora.webp", "WEBP" },
    { "tiles.gif", "GIF" },
};
#define N_IMAGES (int)(sizeof images / sizeof *images)
#define MAX_SIDE 4096                   /* bigger images are decoded smaller */

static struct {                         /* survives a restart: see capk_keep */
    int index;
    float zoom;                         /* 1: fits the screen */
    float cx, cy;                       /* the image point at the middle of the view, 0..1 */
} kept = { 0, 1, 0.5f, 0.5f };

static capk_anim *anim;                 /* the image, or NULL if it did not decode */
static capk_canvas img;                 /* its frame: the next is decoded into the same pixels */
static int loaded = -1;                 /* the index anim holds */

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.0f); }
static int bar_h(capk_app *a) { return capk_dp(a, 56); }

static capk_box top_bar(capk_app *a)            /* the name and the format, size and zoom */
{
    capk_box b = { 0, 0, a->width, a->safe_top + bar_h(a) };
    return b;
}
static capk_box bottom_bar(capk_app *a)         /* PREV, FIT or 1:1, NEXT */
{
    int h = a->safe_bottom + bar_h(a);
    capk_box b = { 0, a->height - h, a->width, h };
    return b;
}
static capk_box view(capk_app *a)               /* where the image goes */
{
    capk_box t = top_bar(a), b = bottom_bar(a);
    capk_box v = { 0, t.h, a->width, b.y - t.h };
    return v;
}
static capk_box button(capk_app *a, int i)
{
    capk_box s = capk_safe(a), b = bottom_bar(a);
    int m = capk_dp(a, 8);
    capk_box row = { s.x + m, b.y + m, s.w - 2 * m, bar_h(a) - 2 * m };
    return capk_cell(row, i, 3, m);
}
static capk_box theme_box(capk_app *a)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8), w = CAPK_THEME_W * scale(a);
    capk_box b = { s.x + s.w - w - m, s.y + m, w, bar_h(a) - 2 * m };
    return b;
}

/* ------------------------------------------------------------------ the image and the view */

static void load(capk_app *a, int index)
{
    if (loaded == index) return;
    capk_anim_close(anim);
    anim = NULL;
    img = (capk_canvas){ NULL, 0, 0, 0 };
    loaded = index;
    size_t size;
    void *data = capk_asset(a, images[index].file, &size);
    if (!data) { LOGE("view: no asset %s", images[index].file); return; }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    anim = capk_anim_open(a, data, size, MAX_SIDE, MAX_SIDE);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    free(data);
    long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    if (!anim) { LOGE("view: %s did not decode", images[index].file); return; }
    img = *capk_anim_frame(anim);
    LOGI("view: %s %s %dx%d decoded in %ld ms%s", images[index].file, images[index].format,
         img.w, img.h, ms, capk_anim_animated(anim) ? ", animated" : "");
}

static void go(capk_app *a, int index)
{
    kept.index = (index + N_IMAGES) % N_IMAGES;
    kept.zoom = 1;
    kept.cx = kept.cy = 0.5f;
    load(a, kept.index);
    capk_redraw(a);
}

/* screen pixels per image pixel when the image fits the view */
static float fit(capk_app *a)
{
    capk_box v = view(a);
    if (!img.px) return 1;
    float fx = (float)v.w / img.w, fy = (float)v.h / img.h;
    return fx < fy ? fx : fy;
}
static float max_zoom(capk_app *a)              /* up to 8 screen pixels per image pixel */
{
    float z = 8 / fit(a);
    return z > 4 ? z : 4;
}

/* Keep the zoom in range, and the view on the image: a side smaller than the view is
   centered, a bigger one covers it. */
static void clamp(capk_app *a)
{
    if (kept.zoom < 1) kept.zoom = 1;
    if (kept.zoom > max_zoom(a)) kept.zoom = max_zoom(a);
    if (!img.px) return;
    capk_box v = view(a);
    float s = fit(a) * kept.zoom;
    float hw = v.w / (2 * s * img.w), hh = v.h / (2 * s * img.h);   /* half the view, 0..1 */
    kept.cx = hw >= 0.5f ? 0.5f : kept.cx < hw ? hw : kept.cx > 1 - hw ? 1 - hw : kept.cx;
    kept.cy = hh >= 0.5f ? 0.5f : kept.cy < hh ? hh : kept.cy > 1 - hh ? 1 - hh : kept.cy;
}

/* zoom to z, keeping the image point under screen x, y where it is */
static void zoom_at(capk_app *a, float z, float x, float y)
{
    if (!img.px) return;
    capk_box v = view(a);
    float s0 = fit(a) * kept.zoom;
    float ix = kept.cx + (x - (v.x + v.w / 2.0f)) / (s0 * img.w);
    float iy = kept.cy + (y - (v.y + v.h / 2.0f)) / (s0 * img.h);
    kept.zoom = z;
    clamp(a);
    float s1 = fit(a) * kept.zoom;
    kept.cx = ix - (x - (v.x + v.w / 2.0f)) / (s1 * img.w);
    kept.cy = iy - (y - (v.y + v.h / 2.0f)) / (s1 * img.h);
    clamp(a);
    capk_redraw(a);
}

static void pan(capk_app *a, float dx, float dy)
{
    if (!img.px) return;
    float s = fit(a) * kept.zoom;
    kept.cx -= dx / (s * img.w);
    kept.cy -= dy / (s * img.h);
    clamp(a);
    capk_redraw(a);
}

static int fitted(void) { return kept.zoom < 1.001f; }

void app_init(capk_app *a)
{
    if (capk_keep(a, &kept, sizeof kept) && (kept.index < 0 || kept.index >= N_IMAGES))
        kept.index = 0;
    load(a, kept.index);
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bar, key, ink, dim, check_a, check_b; } palette;
static const palette light = {
    RGB(236, 238, 242), RGB(214, 218, 226), RGB(30, 34, 44), RGB(100, 106, 120),
    RGB(250, 250, 252), RGB(226, 228, 234),
};
static const palette dark = {
    RGB(24, 26, 32), RGB(48, 52, 62), RGB(232, 234, 240), RGB(150, 156, 170),
    RGB(44, 46, 52), RGB(34, 36, 42),
};

static float swipe;                     /* a swipe in progress, at fit: the image follows it */

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a);
    clamp(a);

    capk_box v = view(a);
    int sq = capk_dp(a, 12);                        /* the checkerboard, fixed to the view */
    for (int y = v.y; y < v.y + v.h; y += sq)
        for (int x = v.x; x < v.x + v.w; x += sq)
            capk_rect(c, x, y, sq, sq, ((x - v.x) / sq + (y - v.y) / sq) % 2 ? p->check_b : p->check_a);
    if (anim) {
        capk_anim_frame(anim);                      /* on to the next frame, when it is time */
        float sc = fit(a) * kept.zoom;
        int w = (int)lroundf(img.w * sc), h = (int)lroundf(img.h * sc);
        int x = (int)lroundf(v.x + v.w / 2.0f - kept.cx * w + swipe);
        int y = (int)lroundf(v.y + v.h / 2.0f - kept.cy * h);
        capk_image_draw(c, &img, x, y, w, h);
    } else {
        capk_text_center(c, v, s, p->ink, "CANNOT DECODE THIS ONE");
    }

    /* the bars, over an image that reaches under them */
    capk_box t = top_bar(a), b = bottom_bar(a), safe = capk_safe(a);
    capk_rect(c, t.x, t.y, t.w, t.h, p->bar);
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    int m = capk_dp(a, 12), tx = safe.x + m, line = (bar_h(a) - 2 * 7 * s - 3 * s) / 2;
    char info[64], name[40];
    snprintf(name, sizeof name, "%d/%d %s", kept.index + 1, N_IMAGES, images[kept.index].file);
    if (img.px)
        snprintf(info, sizeof info, "%s %dx%d%s AT %d%%", images[kept.index].format, img.w, img.h,
                 capk_anim_animated(anim) ? " ANIMATED" : "", (int)lroundf(fit(a) * kept.zoom * 100));
    else
        snprintf(info, sizeof info, "%s", images[kept.index].format);
    int room = theme_box(a).x - tx - m;
    int ts = capk_text_fit(s, 1, room, name);
    capk_text(c, tx, safe.y + line, ts, p->ink, name);
    capk_text(c, tx, safe.y + line + 7 * s + 3 * s, capk_text_fit(s, 1, room, info), p->dim, info);
    capk_theme_button(c, a, theme_box(a), s, p->key, p->ink);
    capk_button(c, button(a, 0), s, p->key, p->ink, "PREV");
    capk_button(c, button(a, 1), s, p->key, p->ink, fitted() ? "1:1" : "FIT");
    capk_button(c, button(a, 2), s, p->key, p->ink, "NEXT");
}

/* ------------------------------------------------------------------ input */

static void toggle_zoom(capk_app *a, float x, float y)     /* FIT, 1:1, double tap */
{
    float one = 1 / fit(a);                                 /* the zoom of 1:1 pixels */
    zoom_at(a, fitted() ? (one > 1.5f ? one : 3) : 1, x, y);
}

static int key(capk_app *a, const AInputEvent *e)
{
    if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 0;
    capk_box v = view(a);
    float mx = v.x + v.w / 2.0f, my = v.y + v.h / 2.0f, step = capk_dp(a, 48);
    switch (AKeyEvent_getKeyCode(e)) {
    case AKEYCODE_DPAD_LEFT:  if (fitted()) go(a, kept.index - 1); else pan(a, step, 0); break;
    case AKEYCODE_DPAD_RIGHT: if (fitted()) go(a, kept.index + 1); else pan(a, -step, 0); break;
    case AKEYCODE_DPAD_UP:    pan(a, 0, step); break;
    case AKEYCODE_DPAD_DOWN:  pan(a, 0, -step); break;
    case AKEYCODE_PAGE_UP:    go(a, kept.index - 1); break;
    case AKEYCODE_PAGE_DOWN: case AKEYCODE_SPACE: go(a, kept.index + 1); break;
    case AKEYCODE_PLUS: case AKEYCODE_EQUALS: case AKEYCODE_NUMPAD_ADD:
        zoom_at(a, kept.zoom * 1.25f, mx, my); break;
    case AKEYCODE_MINUS: case AKEYCODE_NUMPAD_SUBTRACT:
        zoom_at(a, kept.zoom / 1.25f, mx, my); break;
    case AKEYCODE_0: toggle_zoom(a, mx, my); break;
    default: return 0;
    }
    return 1;
}

/* the gesture in progress */
static struct {
    int on;                             /* a finger is down in the view */
    float last_x, last_y, start_x;      /* the first finger */
    int pinch;                          /* two fingers: zooming */
    float dist0, zoom0;                 /* at the pinch's start */
    int64_t last_tap;                   /* ns: for a double tap */
    float tap_x, tap_y;
    int moved;
} g;

static float spread(const AInputEvent *e, float *mx, float *my)   /* fingers 0 and 1 */
{
    float x0 = AMotionEvent_getX(e, 0), y0 = AMotionEvent_getY(e, 0);
    float x1 = AMotionEvent_getX(e, 1), y1 = AMotionEvent_getY(e, 1);
    *mx = (x0 + x1) / 2;
    *my = (y0 + y1) / 2;
    return hypotf(x1 - x0, y1 - y0);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t act = AMotionEvent_getAction(e);
    int action = act & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);

    if (action == AMOTION_EVENT_ACTION_SCROLL) {                     /* a mouse wheel */
        float notches = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0);
        if (notches) zoom_at(a, kept.zoom * powf(1.25f, notches), x, y);
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        g.on = 0;
        if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
        for (int i = 0; i < 3; i++)
            if (capk_inside(button(a, i), x, y)) {
                if (i == 1) { capk_box v = view(a); toggle_zoom(a, v.x + v.w / 2.0f, v.y + v.h / 2.0f); }
                else go(a, kept.index + (i ? 1 : -1));
                return 1;
            }
        if (!capk_inside(view(a), x, y)) return 1;
        int64_t now = AMotionEvent_getEventTime(e);
        if (now - g.last_tap < 300000000LL && hypotf(x - g.tap_x, y - g.tap_y) < capk_dp(a, 40)) {
            toggle_zoom(a, x, y);
            g.last_tap = 0;
            return 1;
        }
        g.on = 1; g.pinch = 0; g.moved = 0;
        g.last_x = g.start_x = x; g.last_y = y;
        g.last_tap = now; g.tap_x = x; g.tap_y = y;
        return 1;
    }
    if (!g.on) return 1;
    if (action == AMOTION_EVENT_ACTION_POINTER_DOWN && AMotionEvent_getPointerCount(e) >= 2) {
        float mx, my;
        g.dist0 = spread(e, &mx, &my);
        g.zoom0 = kept.zoom;
        g.pinch = 1; g.moved = 1;
        g.last_x = mx; g.last_y = my;
        swipe = 0;
    } else if (action == AMOTION_EVENT_ACTION_MOVE) {
        if (g.pinch && AMotionEvent_getPointerCount(e) >= 2) {
            float mx, my, d = spread(e, &mx, &my);
            pan(a, mx - g.last_x, my - g.last_y);                    /* the fingers move it */
            if (g.dist0 > 0) zoom_at(a, g.zoom0 * d / g.dist0, mx, my); /* and spread it */
            g.last_x = mx; g.last_y = my;
        } else if (!g.pinch) {
            if (fabsf(x - g.start_x) > capk_dp(a, 8)) g.moved = 1;
            if (fitted()) swipe = x - g.start_x;
            else pan(a, x - g.last_x, y - g.last_y);
            g.last_x = x; g.last_y = y;
            capk_redraw(a);
        }
    } else if (action == AMOTION_EVENT_ACTION_POINTER_UP) {
        /* back to one finger: it pans from where it is, whichever one lifted */
        int up = (act & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
        int left = up == 0 ? 1 : 0;
        g.pinch = 0;
        g.last_x = g.start_x = AMotionEvent_getX(e, left);
        g.last_y = AMotionEvent_getY(e, left);
    } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
        g.on = 0;
        if (g.moved) g.last_tap = 0;                                 /* a drag is not a tap */
        if (swipe && action == AMOTION_EVENT_ACTION_UP && fabsf(swipe) > view(a).w / 5.0f) {
            int dir = swipe < 0 ? 1 : -1;
            swipe = 0;
            go(a, kept.index + dir);
        } else {
            swipe = 0;
            capk_redraw(a);
        }
    }
    return 1;
}
