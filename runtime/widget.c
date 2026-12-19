/* capk widget: the app's widget on the home screen (capk_widget in capk.h). Built in with WIDGET := 1
 * in the app's Makefile, which also puts the class capk.Widget in the APK (tools/mkdex.c): a
 * BroadcastReceiver that loads this library, and whose onReceive is the function below. Android
 * calls it when the launcher has a new widget or another size for one, and after a reboot or a
 * new version of the app; so does a tap on a place that capk_widget_tap named. What goes to the
 * launcher are pictures, made here and sent by runtime/jni.c. All of it is on the main thread. */
#include "capk.h"
#include <jni.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_TAPS = 32, MAX_LABEL = 64 };

static struct {
    capk_app *app;
    void (*draw)(capk_app *a, capk_canvas *c);
    void (*tap)(capk_app *a, int what);
    int old;                            /* what it shows is: draw it when the app leaves the screen */
    int tapping;                        /* tap() runs, and it is drawn after that */
    uint32_t *px;                       /* the picture being made */
    capk__tap taps[MAX_TAPS];
    char labels[MAX_TAPS][MAX_LABEL];
    int ntaps;
} widget;

void capk_widget_tap(capk_box b, int what, const char *label)
{
    if (widget.ntaps == MAX_TAPS || b.w <= 0 || b.h <= 0) return;
    char *to = widget.labels[widget.ntaps];
    size_t n = label ? strlen(label) : 0;
    if (n >= MAX_LABEL) n = capk_utf8_start(label, MAX_LABEL - 1);
    if (n) memcpy(to, label, n);
    to[n] = 0;
    widget.taps[widget.ntaps++] = (capk__tap){ b, what, n ? to : NULL };
}

/* one picture; its pixels are there until the next */
static int picture(capk_app *a, float w, float h, int dpi, int dark, capk__widget_page *p)
{
    capk_canvas c = { NULL, (int)lroundf(w * (float)dpi / 160), (int)lroundf(h * (float)dpi / 160), 0 };
    if (c.w < 1) c.w = 1;
    if (c.h < 1) c.h = 1;
    c.stride = c.w;
    free(widget.px);
    c.px = widget.px = calloc((size_t)c.w * (size_t)c.h, sizeof *c.px);
    if (!c.px) { LOGE("widget: no memory for %d x %d pixels", c.w, c.h); return -1; }
    int old_dpi = a->dpi, old_dark = a->dark;
    a->dpi = dpi;
    a->dark = dark;
    widget.ntaps = 0;
    widget.draw(a, &c);
    a->dpi = old_dpi;
    a->dark = old_dark;
    *p = (capk__widget_page){ c, widget.taps, widget.ntaps };
    return 0;
}

static void show(void)
{
    widget.old = 0;
    capk__widget_show(widget.app, picture);
    free(widget.px);
    widget.px = NULL;
}

void capk_widget_update(capk_app *a)
{
    if (!widget.draw) return;
    if (a->resumed || widget.tapping) widget.old = 1;
    else show();
}

static void on_life(int resumed) { if (!resumed && widget.old) show(); }

void capk_widget(capk_app *a, void (*draw)(capk_app *a, capk_canvas *c), void (*tap)(capk_app *a, int what))
{
    widget.app = a;
    widget.draw = draw;
    widget.tap = tap;
    capk_on_lifecycle(on_life);
    capk__on_theme = capk_widget_update;
}

__attribute__((visibility("default")))
void Java_capk_Widget_onReceive(JNIEnv *env, jobject self, jobject context, jobject intent)
{
    (void)self;
    capk__wake(env, context);           /* app_init, if the process is new */
    int what = 0, tapped = capk__widget_tapped(env, intent, &what);
    if (tapped < 0 || !widget.draw) return;
    if (tapped) LOGI("widget: tapped %d", what);
    widget.tapping = 1;
    if (tapped && widget.tap) widget.tap(widget.app, what);
    widget.tapping = 0;
    show();
}
