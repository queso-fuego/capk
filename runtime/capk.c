/* capk runtime: NativeActivity glue + software rendering. See capk.h. */
#include "capk.h"
#include <android/native_window.h>
#include <android/looper.h>
#include <android/configuration.h>
#include <android/choreographer.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>

#define LOOPER_ID_INPUT 1
#define LOOPER_ID_REDRAW 2

/* One app state per process. Android can run two instances of the activity at once (a
 * second launch intent can start a new one while the old one is still stopping), so every
 * callback checks it concerns the current activity, window or input queue: the old
 * instance's teardown must not touch the new one's state. An activity becomes current when
 * created, resumed or given a window. */
static capk_app app;
static int redraw_pipe[2] = {-1, -1};   /* per process: made by the first onCreate */
static int redraw_pending;
static int frame_posted;      /* a choreographer callback is outstanding */
static int64_t last_frame_ns;
static intptr_t frame_gen;    /* bumped per activity: stale callbacks are ignored */
static void (*lifecycle_hooks[4])(int resumed);

void capk__on_lifecycle(void (*fn)(int resumed))
{
    for (size_t i = 0; i < sizeof lifecycle_hooks / sizeof *lifecycle_hooks; i++) {
        if (lifecycle_hooks[i] == fn) return;
        if (!lifecycle_hooks[i]) { lifecycle_hooks[i] = fn; return; }
    }
    LOGE("too many lifecycle hooks");
}

static void run_lifecycle_hooks(int resumed)
{
    for (size_t i = 0; i < sizeof lifecycle_hooks / sizeof *lifecycle_hooks; i++)
        if (lifecycle_hooks[i]) lifecycle_hooks[i](resumed);
}

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* ------------------------------------------------------------------ draw */

static void draw_now(void)
{
    if (!app.window) return;
    ANativeWindow_Buffer b;
    if (ANativeWindow_lock(app.window, &b, NULL) != 0) {
        LOGE("ANativeWindow_lock failed");
        return;
    }
    if (b.format != WINDOW_FORMAT_RGBX_8888 && b.format != WINDOW_FORMAT_RGBA_8888) {
        LOGE("unexpected window format %d", b.format);
        ANativeWindow_unlockAndPost(app.window);
        return;
    }
    if (!app.animating) app.frame_ns = now_ns();
    capk_canvas c = { b.bits, b.width, b.height, b.stride };
    app.width = b.width;
    app.height = b.height;
    app_draw(&app, &c);
    ANativeWindow_unlockAndPost(app.window);
}

void capk_redraw(capk_app *a)
{
    (void)a;
    if (redraw_pending || redraw_pipe[1] < 0) return;
    redraw_pending = 1;
    char x = 1;
    if (write(redraw_pipe[1], &x, 1) != 1) redraw_pending = 0;
}

/* ------------------------------------------------------------------ animation */

static void post_frame(void);

static void on_frame(int64_t frame_ns, void *data)
{
    if ((intptr_t)data != frame_gen) return;   /* posted by a destroyed activity */
    frame_posted = 0;
    if (!app.animating || !app.resumed || !app.window) { last_frame_ns = 0; return; }
    float dt = last_frame_ns ? (float)(frame_ns - last_frame_ns) * 1e-9f : 1.0f / 60;
    if (dt > 0.1f) dt = 0.1f;          /* after a stall, don't jump the simulation */
    if (dt < 0) dt = 0;
    last_frame_ns = frame_ns;
    app.frame_ns = frame_ns;
    app.dt = dt;
    post_frame();                      /* before drawing, so app_draw may stop it */
    draw_now();
}

static void post_frame(void)
{
    if (frame_posted || !app.animating || !app.resumed || !app.window) return;
    AChoreographer *ch = AChoreographer_getInstance();
    if (!ch) { LOGE("no AChoreographer on this thread"); return; }
    frame_posted = 1;
    AChoreographer_postFrameCallback64(ch, on_frame, (void *)frame_gen);
}

void capk_animate(capk_app *a, int on)
{
    (void)a;
    on = !!on;
    if (app.animating == on) return;
    app.animating = on;
    if (on) { last_frame_ns = 0; post_frame(); }
    /* off: an outstanding callback sees animating == 0 and does nothing */
}

static int on_redraw_fd(int fd, int events, void *data)
{
    (void)events; (void)data;
    char buf[16];
    while (read(fd, buf, sizeof buf) > 0) {}
    redraw_pending = 0;
    if (!app.animating || !app.resumed) draw_now();   /* animating: next vsync draws */
    return 1;
}

/* ------------------------------------------------------------------ input */

/* data is the queue itself: each instance's queue is drained, whichever is current */
static int on_input_fd(int fd, int events, void *data)
{
    (void)fd; (void)events;
    AInputQueue *q = data;
    AInputEvent *ev = NULL;
    while (AInputQueue_getEvent(q, &ev) >= 0) {
        if (AInputQueue_preDispatchEvent(q, ev)) continue;
        int handled = app_input(&app, ev);
        AInputQueue_finishEvent(q, ev, handled);
    }
    return 1;
}

/* ------------------------------------------------------------------ lifecycle */

static void onStart(ANativeActivity *a) { (void)a; LOGI("onStart"); }
static void onStop(ANativeActivity *a) { (void)a; LOGI("onStop"); }
static void onResume(ANativeActivity *a)
{
    LOGI("onResume");
    app.activity = a;
    app.resumed = 1;
    last_frame_ns = 0;
    run_lifecycle_hooks(1);
    post_frame();
    capk_redraw(&app);
}
static void onPause(ANativeActivity *a)
{
    LOGI("onPause");
    if (a != app.activity) return;
    app.resumed = 0;
    run_lifecycle_hooks(0);
}

/* the redraw pipe stays: it belongs to the process, and another instance may be current */
static void onDestroy(ANativeActivity *a) { (void)a; LOGI("onDestroy"); }

/* the system bars' insets, as the window reports them now; redraw if they moved */
static void update_insets(void)
{
    int t = app.safe_top, b = app.safe_bottom, l = app.safe_left, r = app.safe_right;
    if (capk__read_insets(&app)) return;
    if (t != app.safe_top || b != app.safe_bottom || l != app.safe_left || r != app.safe_right) {
        LOGI("insets: top %d, bottom %d, left %d, right %d", app.safe_top, app.safe_bottom,
             app.safe_left, app.safe_right);
        capk_redraw(&app);
    }
}

static void onWindowFocusChanged(ANativeActivity *a, int focused)
{
    if (a != app.activity) return;
    app.focused = focused;
    if (focused) update_insets();
}

static void onNativeWindowCreated(ANativeActivity *a, ANativeWindow *w)
{
    LOGI("window created %dx%d", ANativeWindow_getWidth(w), ANativeWindow_getHeight(w));
    app.activity = a;
    app.window = w;
    ANativeWindow_setBuffersGeometry(w, 0, 0, WINDOW_FORMAT_RGBX_8888);
    update_insets();
    draw_now();
    post_frame();
}

static void onNativeWindowResized(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    if (w != app.window) return;
    update_insets();
    capk_redraw(&app);
}

static void onNativeWindowRedrawNeeded(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    if (w == app.window) draw_now();   /* must finish drawing before returning */
}

static void onNativeWindowDestroyed(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    LOGI("window destroyed%s", w == app.window ? "" : " (not current)");
    if (w == app.window) app.window = NULL;
}

static void onInputQueueCreated(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    app.input = q;
    AInputQueue_attachLooper(q, ALooper_forThread(), LOOPER_ID_INPUT, on_input_fd, q);
}

static void onInputQueueDestroyed(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    AInputQueue_detachLooper(q);
    if (q == app.input) app.input = NULL;
}

static void onConfigurationChanged(ANativeActivity *a)
{
    if (a != app.activity) return;
    update_insets();
    capk_redraw(&app);
}

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity *activity, void *saved, size_t saved_size)
{
    (void)saved; (void)saved_size;
    LOGI("onCreate (sdk %d)", activity->sdkVersion);
    memset(&app, 0, sizeof app);
    frame_gen++;
    frame_posted = 0;
    last_frame_ns = 0;
    redraw_pending = 0;
    app.activity = activity;

    ANativeActivityCallbacks *cb = activity->callbacks;
    cb->onStart = onStart;
    cb->onResume = onResume;
    cb->onPause = onPause;
    cb->onStop = onStop;
    cb->onDestroy = onDestroy;
    cb->onWindowFocusChanged = onWindowFocusChanged;
    cb->onNativeWindowCreated = onNativeWindowCreated;
    cb->onNativeWindowResized = onNativeWindowResized;
    cb->onNativeWindowRedrawNeeded = onNativeWindowRedrawNeeded;
    cb->onNativeWindowDestroyed = onNativeWindowDestroyed;
    cb->onInputQueueCreated = onInputQueueCreated;
    cb->onInputQueueDestroyed = onInputQueueDestroyed;
    cb->onConfigurationChanged = onConfigurationChanged;

    /* non-blocking: on_redraw_fd drains it in a loop on the UI thread */
    if (redraw_pipe[0] < 0 && pipe(redraw_pipe) == 0) {
        for (int i = 0; i < 2; i++) {
            fcntl(redraw_pipe[i], F_SETFL, fcntl(redraw_pipe[i], F_GETFL) | O_NONBLOCK);
            fcntl(redraw_pipe[i], F_SETFD, FD_CLOEXEC);
        }
        ALooper_addFd(ALooper_forThread(), redraw_pipe[0], LOOPER_ID_REDRAW,
                      ALOOPER_EVENT_INPUT, on_redraw_fd, NULL);
    }
    AConfiguration *cfg = AConfiguration_new();
    AConfiguration_fromAssetManager(cfg, activity->assetManager);
    app.dpi = AConfiguration_getDensity(cfg);
    AConfiguration_delete(cfg);
    if (app.dpi <= 0 || app.dpi == ACONFIGURATION_DENSITY_NONE) app.dpi = 160;
    app.safe_top = app.safe_bottom = 48 * app.dpi / 160;
    app_init(&app);
}
