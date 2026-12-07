/* capk runtime: NativeActivity glue + software rendering. See capk.h. */
#include "capk.h"
#include <android/native_window.h>
#include <android/looper.h>
#include <android/configuration.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#define LOOPER_ID_INPUT 1
#define LOOPER_ID_REDRAW 2

static capk_app app;
static int redraw_pipe[2] = {-1, -1};
static int redraw_pending;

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

static int on_redraw_fd(int fd, int events, void *data)
{
    (void)events; (void)data;
    char buf[16];
    while (read(fd, buf, sizeof buf) > 0) {}
    redraw_pending = 0;
    draw_now();
    return 1;
}

/* ------------------------------------------------------------------ input */

static int on_input_fd(int fd, int events, void *data)
{
    (void)fd; (void)events; (void)data;
    AInputEvent *ev = NULL;
    while (app.input && AInputQueue_getEvent(app.input, &ev) >= 0) {
        if (AInputQueue_preDispatchEvent(app.input, ev)) continue;
        int handled = app_input(&app, ev);
        AInputQueue_finishEvent(app.input, ev, handled);
    }
    return 1;
}

/* ------------------------------------------------------------------ lifecycle */

static void onStart(ANativeActivity *a) { (void)a; LOGI("onStart"); }
static void onStop(ANativeActivity *a) { (void)a; LOGI("onStop"); }
static void onResume(ANativeActivity *a) { (void)a; LOGI("onResume"); app.resumed = 1; capk_redraw(&app); }
static void onPause(ANativeActivity *a) { (void)a; LOGI("onPause"); app.resumed = 0; }

static void onDestroy(ANativeActivity *a)
{
    (void)a;
    LOGI("onDestroy");
    ALooper *l = ALooper_forThread();
    if (redraw_pipe[0] >= 0) {
        ALooper_removeFd(l, redraw_pipe[0]);
        close(redraw_pipe[0]);
        close(redraw_pipe[1]);
        redraw_pipe[0] = redraw_pipe[1] = -1;
    }
}

static void onWindowFocusChanged(ANativeActivity *a, int focused)
{
    (void)a;
    app.focused = focused;
}

static void onNativeWindowCreated(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    LOGI("window created %dx%d", ANativeWindow_getWidth(w), ANativeWindow_getHeight(w));
    app.window = w;
    ANativeWindow_setBuffersGeometry(w, 0, 0, WINDOW_FORMAT_RGBX_8888);
    draw_now();
}

static void onNativeWindowResized(ANativeActivity *a, ANativeWindow *w)
{
    (void)a; (void)w;
    capk_redraw(&app);
}

static void onNativeWindowRedrawNeeded(ANativeActivity *a, ANativeWindow *w)
{
    (void)a; (void)w;
    draw_now();   /* must finish drawing before returning */
}

static void onNativeWindowDestroyed(ANativeActivity *a, ANativeWindow *w)
{
    (void)a; (void)w;
    LOGI("window destroyed");
    app.window = NULL;
}

static void onInputQueueCreated(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    app.input = q;
    AInputQueue_attachLooper(q, ALooper_forThread(), LOOPER_ID_INPUT, on_input_fd, NULL);
}

static void onInputQueueDestroyed(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    AInputQueue_detachLooper(q);
    app.input = NULL;
}

static void onConfigurationChanged(ANativeActivity *a) { (void)a; capk_redraw(&app); }

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity *activity, void *saved, size_t saved_size)
{
    (void)saved; (void)saved_size;
    LOGI("onCreate (sdk %d)", activity->sdkVersion);
    memset(&app, 0, sizeof app);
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
    if (pipe(redraw_pipe) == 0) {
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
