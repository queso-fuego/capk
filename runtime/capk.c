/* capk runtime: NativeActivity glue + software rendering. See capk.h. */
#include "capk.h"
#include <android/native_window.h>
#include <android/looper.h>
#include <android/configuration.h>
#include <android/choreographer.h>
#include <sys/system_properties.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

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
static void (*lifecycle_hooks[8])(int resumed);
static char data_dir[512];    /* the activity's internalDataPath, kept after onDestroy */
const char *capk__data_dir(void) { return data_dir; }
int capk__recording;          /* and this, for the microphone */
int capk__background;         /* here, not in jni.c, since audio.c reads it in every app with sound */
static int test_mode;         /* debug.capk.test=1: F12 lists the screen, F11 does debug.capk.do (tests/device_test.c) */
static unsigned frames;       /* drawn by this process */
static int ui_dirty = 1;      /* GL mode: app_draw's layer must be drawn again */
void (*capk__on_theme)(capk_app *a);  /* set by capk_widget (runtime/widget.c) */
const capk__gl_hooks *capk__gl;   /* set by capk_gl (runtime/gl.c) */
static void *keep_ptr;        /* capk_keep's struct */
static size_t keep_size;
static void *saved_copy;      /* the state onCreate received, until capk_keep takes it */
static size_t saved_copy_size;

#define KEEP_MAGIC 0x6b706163u  /* "capk" */
#define KEEP_MAX (256 << 10)
typedef struct { uint32_t magic, size; } keep_header;

void capk_on_lifecycle(void (*fn)(int resumed))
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

/* ------------------------------------------------------------------ draw */

static void draw_now(void)
{
    if (!app.window) return;
    if (capk__gl) {                    /* GL mode: gl.c draws the scene and app_draw's layer */
        if (!app.animating) app.frame_ns = capk_now_ns();
        int ui = ui_dirty;
        ui_dirty = 0;
        if (capk__gl->frame(&app, ui)) frames++;
        else ui_dirty |= ui;
        return;
    }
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
    if (!app.animating) app.frame_ns = capk_now_ns();
    capk_canvas c = { b.bits, b.width, b.height, b.stride };
    app.width = b.width;
    app.height = b.height;
    capk__ui_frame();
    if (capk__access) capk__access->begin(&c);
    app_draw(&app, &c);
    if (capk__access) capk__access->end(&app, &c);
    frames++;
    ANativeWindow_unlockAndPost(app.window);
}

void capk__draw(void)
{
    ui_dirty = 1;
    draw_now();
}

void capk_redraw(capk_app *a)
{
    (void)a;
    ui_dirty = 1;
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

/* test mode: describe the screen in the log, for tests/device_test.c to read */
static void list_screen(void)
{
    LOGI("test: screen %d %d dpi %d insets %d %d %d %d frames %u", app.width, app.height,
         app.dpi, app.safe_top, app.safe_bottom, app.safe_left, app.safe_right, frames);
    capk_box b;
    const char *label;
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++)
        LOGI("test: button %d %d %d %d %s", b.x, b.y, b.w, b.h, label);
    LOGI("test: end");
}

void capk__input(const AInputEvent *e)
{
    capk__typed(&app);
    app_input(&app, e);
    capk__typed(&app);
}

/* data is the queue itself: each instance's queue is drained, whichever is current */
static int on_input_fd(int fd, int events, void *data)
{
    (void)fd; (void)events;
    AInputQueue *q = data;
    AInputEvent *ev = NULL;
    while (AInputQueue_getEvent(q, &ev) >= 0) {
        if (AInputQueue_preDispatchEvent(q, ev)) continue;
        if (test_mode && AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY
            && AKeyEvent_getKeyCode(ev) == AKEYCODE_F12) {
            if (AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN) list_screen();
            AInputQueue_finishEvent(q, ev, 1);
            continue;
        }
        if (capk__access && AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_MOTION && capk__access_hover(&app, ev)) {
            AInputQueue_finishEvent(q, ev, 1);
            continue;
        }
        if (test_mode && AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY && AKeyEvent_getKeyCode(ev) == AKEYCODE_F11) {
            char what[PROP_VALUE_MAX] = "";
            if (AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN && __system_property_get("debug.capk.do", what) > 0)
                capk__access_test(&app, what);
            AInputQueue_finishEvent(q, ev, 1);
            continue;
        }
        capk__typed(&app);          /* what was typed before the event comes before it, */
        int handled = app_input(&app, ev);
        capk__typed(&app);          /* and what is typed after it goes where it put the cursor */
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

/* the state to keep, with a header so a restart can tell it is the struct it expects. The
   activity frees what this returns. */
static void *onSaveInstanceState(ANativeActivity *a, size_t *out_size)
{
    *out_size = 0;
    if (a != app.activity) return NULL;
    if (!keep_ptr) { LOGI("onSaveInstanceState: nothing kept"); return NULL; }
    keep_header h = { KEEP_MAGIC, (uint32_t)keep_size };
    unsigned char *d = malloc(sizeof h + keep_size);
    if (!d) { LOGE("no memory to save the state"); return NULL; }
    memcpy(d, &h, sizeof h);
    memcpy(d + sizeof h, keep_ptr, keep_size);
    *out_size = sizeof h + keep_size;
    LOGI("onSaveInstanceState: %zu bytes", keep_size);
    return d;
}

int capk_keep(capk_app *a, void *state, size_t size)
{
    (void)a;
    keep_ptr = NULL;
    keep_size = 0;
    if (!state || !size || size > KEEP_MAX) {
        LOGE("capk_keep: %zu bytes is not a size it keeps (1 to %d)", size, KEEP_MAX);
        return 0;
    }
    keep_ptr = state;
    keep_size = size;
    if (!saved_copy) return 0;
    keep_header h;
    memcpy(&h, saved_copy, sizeof h);
    int ok = h.magic == KEEP_MAGIC && h.size == size && saved_copy_size == sizeof h + size;
    if (ok) memcpy(state, (unsigned char *)saved_copy + sizeof h, size);
    else LOGE("capk_keep: the saved state does not fit a %zu-byte struct: not restored", size);
    free(saved_copy);
    saved_copy = NULL;
    return ok;
}

/* the redraw pipe stays: it belongs to the process, and another instance may be current */
/* The process may live on, and its timers and looper callbacks with it, after the activity
   is gone (Back, or the app closing): then a->activity is NULL, and what needs the activity
   (JNI calls, assets) does nothing. Files still work: the data directory is kept. */
static void onDestroy(ANativeActivity *a)
{
    LOGI("onDestroy");
    if (a != app.activity) return;
    app.activity = NULL;
    if (capk__gl) capk__gl->destroy();
}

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
    if (focused) {
        update_insets();
        capk__access_open(&app);
    }
}

static void onNativeWindowCreated(ANativeActivity *a, ANativeWindow *w)
{
    LOGI("window created %dx%d", ANativeWindow_getWidth(w), ANativeWindow_getHeight(w));
    app.activity = a;
    app.window = w;
    ui_dirty = 1;
    if (capk__gl) capk__gl->window(&app, w);      /* EGL sets the buffers up */
    else ANativeWindow_setBuffersGeometry(w, 0, 0, WINDOW_FORMAT_RGBX_8888);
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
    if (w != app.window) return;
    if (capk__gl) capk__gl->window(&app, NULL);   /* before the window is gone */
    app.window = NULL;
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

/* ------------------------------------------------------------------ light and dark */

/* a->config as it is now (and a->dpi from it); logs a change of size or orientation */
static void read_config(void)
{
    static AConfiguration *cfg;     /* one for the process: app is cleared at each onCreate */
    if (!app.activity) return;
    if (!cfg) cfg = AConfiguration_new();
    int w = app.config ? AConfiguration_getScreenWidthDp(cfg) : -1;
    int h = app.config ? AConfiguration_getScreenHeightDp(cfg) : -1;
    app.config = cfg;
    if (capk__read_config(&app, cfg))               /* no JNI: the one of the start */
        AConfiguration_fromAssetManager(cfg, app.activity->assetManager);
    app.dpi = AConfiguration_getDensity(cfg);
    if (app.dpi <= 0 || app.dpi == ACONFIGURATION_DENSITY_NONE) app.dpi = 160;
    if (w != AConfiguration_getScreenWidthDp(cfg) || h != AConfiguration_getScreenHeightDp(cfg))
        LOGI("config: %d x %d dp, %s, %d dpi", AConfiguration_getScreenWidthDp(cfg),
             AConfiguration_getScreenHeightDp(cfg),
             AConfiguration_getOrientation(cfg) == ACONFIGURATION_ORIENTATION_LAND
                 ? "landscape" : "portrait", app.dpi);
}

/* a->dark from the override and the system's setting, and the bars' icons to suit */
static void apply_theme(void)
{
    if (!app.activity) return;
    int night = AConfiguration_getUiModeNight(app.config) == ACONFIGURATION_UI_MODE_NIGHT_YES;
    int dark = app.theme == CAPK_DARK || (app.theme == CAPK_AUTO && night);
    if (dark != app.dark) {
        app.dark = dark;
        capk_redraw(&app);
    }
    LOGI("theme: %s, %s", capk_theme_name(&app), dark ? "dark" : "light");
    capk__light_bars(&app, !dark);
}

/* the override saved by capk_set_theme */
static void load_theme(void)
{
    char *s = capk_load(&app, "capk.theme", NULL);
    app.theme = CAPK_DARK;                        /* down to the name in the file, or AUTO */
    while (s && app.theme > CAPK_AUTO && strcmp(s, capk_theme_name(&app))) app.theme--;
    if (!s) app.theme = CAPK_AUTO;
    free(s);
}

void capk_set_theme(capk_app *a, int theme)
{
    a->theme = theme >= CAPK_AUTO && theme <= CAPK_DARK ? theme : CAPK_AUTO;
    const char *name = capk_theme_name(a);
    if (capk_save(a, "capk.theme", name, strlen(name))) LOGE("theme: cannot save");
    apply_theme();
    capk_redraw(a);
    if (capk__on_theme) capk__on_theme(a);
}

static void onConfigurationChanged(ANativeActivity *a)
{
    if (a != app.activity) return;
    read_config();
    apply_theme();                /* the system's dark mode may have changed */
    update_insets();
    capk_redraw(&app);
}

/* A broadcast, of an alarm (runtime/wake.c) or for the widget (runtime/widget.c), or a job
   (runtime/job.c). In a process that Android has just started for it, app_init runs, without an
   activity, as it can also be after onDestroy. */
void capk__wake(void *env, void *context)
{
    if (data_dir[0]) return;      /* not a new process: app_init ran in it before */
    if (capk__adopt(env, context, data_dir, sizeof data_dir)) return;
    LOGI("started by a broadcast, in a new process");
    app.dpi = 160;
    load_theme();
    app_init(&app);
}

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity *activity, void *saved, size_t saved_size)
{
    LOGI("onCreate (sdk %d)%s", activity->sdkVersion, saved_size ? ", restarting" : "");
    memset(&app, 0, sizeof app);
    frame_gen++;
    frame_posted = 0;
    last_frame_ns = 0;
    redraw_pending = 0;
    ui_dirty = 1;
    capk__gl = NULL;              /* app_init calls capk_gl again */
    app.activity = activity;
    snprintf(data_dir, sizeof data_dir, "%s", activity->internalDataPath);
    char prop[PROP_VALUE_MAX] = "";
    test_mode = __system_property_get("debug.capk.test", prop) > 0 && prop[0] == '1';
    if (test_mode) LOGI("test mode: F12 lists the screen");
    keep_ptr = NULL;              /* app_init calls capk_keep again */
    keep_size = 0;
    free(saved_copy);             /* the saved state is only valid during this call: copy it */
    saved_copy = NULL;
    if (saved && saved_size >= sizeof(keep_header) && (saved_copy = malloc(saved_size))) {
        memcpy(saved_copy, saved, saved_size);
        saved_copy_size = saved_size;
    }

    ANativeActivityCallbacks *cb = activity->callbacks;
    cb->onStart = onStart;
    cb->onResume = onResume;
    cb->onPause = onPause;
    cb->onStop = onStop;
    cb->onDestroy = onDestroy;
    cb->onSaveInstanceState = onSaveInstanceState;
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
    read_config();
    app.safe_top = app.safe_bottom = 48 * app.dpi / 160;
    load_theme();
    apply_theme();
    app_init(&app);
    free(saved_copy);             /* not taken by capk_keep */
    saved_copy = NULL;
}
