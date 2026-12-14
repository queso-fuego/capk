/* hello: pure-C Android app. Shows screen size, last touch, and a tap counter; the theme
 * button switches between the system's light or dark mode, light and dark. */
#include "capk.h"
#include <stdio.h>

static struct { int taps; } kept;      /* survives a restart: see capk_keep */
static int tx = -1, ty = -1, down;

/* the colors, light and dark */
typedef struct { uint32_t bg, bar, title, text, dim, key, touch, touch_up; } palette;
static const palette light = {
    RGB(244, 246, 252), RGB(214, 224, 250), RGB(30, 50, 150), RGB(50, 55, 70),
    RGB(120, 130, 160), RGB(214, 224, 250), RGB(240, 150, 20), RGB(240, 210, 160),
};
static const palette dark = {
    RGB(20, 24, 40), RGB(60, 90, 200), RGB(255, 255, 255), RGB(200, 200, 200),
    RGB(120, 130, 160), RGB(44, 52, 84), RGB(255, 180, 40), RGB(120, 90, 30),
};

void app_init(capk_app *a)
{
    LOGI("hello from C!%s", capk_keep(a, &kept, sizeof kept) ? " (restarted)" : "");
}

static int scale(capk_app *a)          /* text scale from the screen's shorter side */
{
    int side = a->width < a->height ? a->width : a->height;
    return side / 120 > 2 ? side / 120 : 2;
}

/* under the lines of text */
static capk_box theme_box(capk_app *a)
{
    int s = scale(a);
    capk_box safe = capk_safe(a), b = { safe.x + 4 * s, safe.y + 80 * s, CAPK_THEME_W * s, 14 * s };
    return b;
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a);
    capk_box safe = capk_safe(a);
    int top = safe.y, x = safe.x + 4 * s, y;
    char line[64];

    capk_clear(c, p->bg);
    capk_rect(c, 0, 0, c->w, top + 18 * s, p->bar);
    capk_text(c, x, top + 5 * s, s, p->title, "HELLO FROM PLAIN C");

    y = top + 30 * s;
    snprintf(line, sizeof line, "SCREEN %dx%d", c->w, c->h);
    capk_text(c, x, y, s, p->text, line);
    snprintf(line, sizeof line, "DENSITY %d DPI", a->dpi);
    capk_text(c, x, y + 12 * s, s, p->text, line);
    snprintf(line, sizeof line, "TAPS: %d", kept.taps);
    capk_text(c, x, y + 24 * s, s, p->text, line);
    if (tx >= 0) {
        snprintf(line, sizeof line, "TOUCH %d,%d", tx, ty);
        capk_text(c, x, y + 36 * s, s, p->text, line);
    }
    capk_theme_button(c, a, theme_box(a), s, p->key, p->title);
    if (tx >= 0) capk_circle(c, tx, ty, 14 * s, down ? p->touch : p->touch_up);

    /* footer: as large as fits the width */
    const char *foot = "NO JAVA. NO DEX. NO GRADLE.";
    int fs = capk_text_fit(s, 1, safe.w - 8 * s, foot);
    capk_text(c, x, safe.y + safe.h - 10 * fs, fs, p->dim, foot);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    static int on_theme;               /* the touch began on the theme button: it is the button's */
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        on_theme = capk_inside(theme_box(a), x, y);
        if (on_theme) capk_set_theme(a, a->theme + 1);
        else kept.taps++;
    }
    if (on_theme) return 1;
    tx = (int)x;
    ty = (int)y;
    if (action == AMOTION_EVENT_ACTION_DOWN) down = 1;
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) down = 0;
    capk_redraw(a);
    return 1;
}
