/* gltests: scenes drawn by the GPU with OpenGL ES 3 (capk_gl, runtime/gl.c), behind bars drawn
 * in the 5x7 font as in every capk app. A tab per scene under the top bar; each scene puts its
 * own controls in the bottom bar (scenes.h). The first scene is a fountain of particles. */
#include "scenes.h"
#include <GLES3/gl3.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const gl_scene *const scenes[] = { &particles_scene, &shapes_scene };
#define NSCENES (int)(sizeof scenes / sizeof *scenes)

gl_kept kept;
float gl_fps;
static int gl_ok;                     /* capk_gl worked: draw the scenes */
static int64_t start_ns;              /* t = 0 */
static float now_t;                   /* t of the last frame */
static int64_t fps_ns;                /* the frames counted since then */
static int fps_frames;
static char logged[64];               /* the scene and setting last logged with its fps */

/* ------------------------------------------------------------------ look and layout */

static const gl_palette light = {
    RGB(40, 52, 120), RGB(70, 84, 156), RGB(255, 255, 255), RGB(236, 160, 60),
    RGB(255, 255, 255), { 0.93f, 0.94f, 0.97f },
};
static const gl_palette dark = {
    RGB(28, 34, 80), RGB(52, 62, 120), RGB(230, 232, 245), RGB(220, 140, 40),
    RGB(230, 232, 245), { 0.02f, 0.02f, 0.05f },
};
const gl_palette *gl_colors(const capk_app *a) { return a->dark ? &dark : &light; }
int gl_scale(const capk_app *a) { return capk_dp(a, 2.5f); }

static int bar_h(capk_app *a) { return capk_dp(a, 48); }

static capk_box theme_box(capk_app *a)          /* in the top bar, on the right */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 6), w = CAPK_THEME_W * gl_scale(a);
    capk_box b = { s.x + s.w - w - capk_dp(a, 12), s.y + m, w, bar_h(a) - 2 * m };
    return b;
}

static capk_box tab(capk_app *a, int i)          /* a row of tabs under the top bar */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 12);
    capk_box r = { s.x + m, s.y + bar_h(a) + m, s.w - 2 * m, capk_dp(a, 40) };
    return capk_cell(r, i, NSCENES, capk_dp(a, 8));
}

/* the bottom bar, inside the safe area: the scene's controls go in it */
capk_box gl_bottom_bar(const capk_app *a)
{
    capk_box s = capk_safe(a);
    int h = capk_dp(a, 64);
    capk_box b = { s.x, s.y + s.h - h, s.w, h };
    return b;
}

capk_box gl_top(const capk_app *a)
{
    capk_box t = tab((capk_app *)a, 0), b = { 0, 0, a->width, t.y + t.h };
    return b;
}

capk_box gl_cell(capk_box bar, int i) { return capk_cell(bar, i, 3, bar.h / 4); }

void gl_label(capk_app *a, capk_canvas *c, capk_box cell, const char *text)
{
    const gl_palette *p = gl_colors(a);
    int s = gl_scale(a);
    char fps[16];
    if (gl_fps > 0) snprintf(fps, sizeof fps, "%.0f FPS", (double)gl_fps);
    else snprintf(fps, sizeof fps, "- FPS");
    int s1 = capk_text_fit(s, 1, cell.w, text), s2 = capk_text_fit(s * 2 / 3, 1, cell.w, fps);
    int h = 7 * s1 + 4 * s2 + 7 * s2, y = cell.y + (cell.h - h) / 2;
    capk_box l1 = { cell.x, y, cell.w, 7 * s1 }, l2 = { cell.x, y + 7 * s1 + 4 * s2, cell.w, 7 * s2 };
    capk_text_center(c, l1, s1, p->ink, text);
    capk_text_center(c, l2, s2, p->ink, fps);
}

/* ------------------------------------------------------------------ GL */

static void scene(capk_app *a, int fresh)
{
    if (fresh) {
        LOGI("gltests: new GL context");
        for (int i = 0; i < NSCENES; i++) scenes[i]->fresh(a);
    }
    /* the frame rate over half a second; a pause starts it again */
    int64_t ns = a->frame_ns;
    if (!fps_ns || ns - fps_ns > 2000000000 || ns < fps_ns) { fps_ns = ns; fps_frames = 0; }
    else if (++fps_frames, ns - fps_ns >= 500000000) {
        gl_fps = (float)(fps_frames * 1e9 / (double)(ns - fps_ns));
        fps_ns = ns;
        fps_frames = 0;
        char now[64];
        snprintf(now, sizeof now, "%s, %s", scenes[kept.scene]->name, scenes[kept.scene]->info());
        if (strcmp(logged, now)) {    /* once per setting, for tests and benchmarks */
            memcpy(logged, now, sizeof logged);
            LOGI("gltests: %s, %.1f fps, %dx%d", now, (double)gl_fps, a->width, a->height);
        }
        static int shown;             /* the label: redrawn when the number in it changes */
        if ((int)(gl_fps + 0.5f) != shown) { shown = (int)(gl_fps + 0.5f); capk_redraw(a); }
    }
    now_t = (float)((ns - start_ns) % 3600000000000LL * 1e-9);
    const gl_palette *p = gl_colors(a);
    glClearColor(p->bg[0], p->bg[1], p->bg[2], 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    scenes[kept.scene]->draw(a, now_t);
}

/* ------------------------------------------------------------------ app */

void app_init(capk_app *a)
{
    if (!capk_keep(a, &kept, sizeof kept) || kept.magic != KEPT_MAGIC || kept.scene < 0
        || kept.scene >= NSCENES) {
        memset(&kept, 0, sizeof kept);
        kept.magic = KEPT_MAGIC;
    }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    start_ns = (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
    fps_ns = 0;
    gl_fps = 0;
    logged[0] = 0;
    for (int i = 0; i < NSCENES; i++) scenes[i]->init(a);
    gl_ok = capk_gl(a, scene) == 0;
    if (gl_ok) capk_animate(a, 1);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const gl_palette *p = gl_colors(a);
    int s = gl_scale(a), m = capk_dp(a, 12);
    if (!gl_ok) capk_clear(c, RGB(0, 0, 0));
    int under = a->dark ? 0 : a->safe_top;    /* light: the status bar's dark icons on the scene */
    capk_rect(c, 0, under, c->w, a->safe_top + bar_h(a) - under, p->bar);
    capk_text(c, a->safe_left + m, a->safe_top + (bar_h(a) - 7 * s) / 2, s, RGB(255, 255, 255),
              "GL TESTS");
    capk_theme_button(c, a, theme_box(a), s, p->key, RGB(255, 255, 255));
    if (!gl_ok) {
        capk_box b = capk_inset(capk_safe(a), m);
        b.y += bar_h(a);
        b.h -= bar_h(a);
        capk_text_wrap(c, b, s, RGB(255, 255, 255), "THIS PHONE HAS NO OPENGL ES 3", NULL, NULL);
        return;
    }
    for (int i = 0; i < NSCENES; i++) {
        capk_box b = tab(a, i);
        int on = i == kept.scene;
        capk_button(c, b, capk_text_fit(s, 1, b.w - capk_dp(a, 8), scenes[i]->name),
                    on ? p->key_on : p->key, on ? RGB(255, 255, 255) : p->key_ink, scenes[i]->name);
    }
    capk_box bb = gl_bottom_bar(a);
    capk_rect(c, 0, bb.y, c->w, c->h - bb.y, p->bar);      /* under the navigation bar too */
    scenes[kept.scene]->bar(a, c, capk_inset(bb, capk_dp(a, 8)));
}

int app_input(capk_app *a, const AInputEvent *e)
{
    static int dragging;              /* the scene took the tap: moves go to its drag */
    static float last_x, last_y;
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (action == AMOTION_EVENT_ACTION_MOVE && dragging) {
        if (scenes[kept.scene]->drag) scenes[kept.scene]->drag(a, x - last_x, y - last_y);
        last_x = x;
        last_y = y;
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) dragging = 0;
    if (action != AMOTION_EVENT_ACTION_DOWN) return 0;
    dragging = 0;
    if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
    if (!gl_ok) return 0;
    for (int i = 0; i < NSCENES; i++)
        if (capk_inside(tab(a, i), x, y)) {
            kept.scene = i;
            capk_redraw(a);
            return 1;
        }
    if (capk_inside(gl_top(a), x, y)) return 1;      /* the bar, between its buttons */
    int taken = scenes[kept.scene]->tap(a, capk_inset(gl_bottom_bar(a), capk_dp(a, 8)), x, y, now_t);
    dragging = taken && y < gl_bottom_bar(a).y;
    last_x = x;
    last_y = y;
    return taken;
}
