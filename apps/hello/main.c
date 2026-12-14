/* hello: pure-C Android app. Shows screen size, last touch, and a tap counter. */
#include "capk.h"
#include <stdio.h>

static struct { int taps; } kept;      /* survives a restart: see capk_keep */
static int tx = -1, ty = -1, down;

void app_init(capk_app *a)
{
    LOGI("hello from C!%s", capk_keep(a, &kept, sizeof kept) ? " (restarted)" : "");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    int s = c->w / 120;            /* text scale relative to screen width */
    if (s < 2) s = 2;
    int top = a->safe_top, y;
    char line[64];

    capk_clear(c, RGB(20, 24, 40));
    capk_rect(c, 0, 0, c->w, top + 18 * s, RGB(60, 90, 200));
    capk_text(c, 4 * s, top + 5 * s, s, RGB(255, 255, 255), "HELLO FROM PLAIN C");

    y = top + 30 * s;
    snprintf(line, sizeof line, "SCREEN %dx%d", c->w, c->h);
    capk_text(c, 4 * s, y, s, RGB(200, 200, 200), line);
    snprintf(line, sizeof line, "DENSITY %d DPI", a->dpi);
    capk_text(c, 4 * s, y + 12 * s, s, RGB(200, 200, 200), line);
    snprintf(line, sizeof line, "TAPS: %d", kept.taps);
    capk_text(c, 4 * s, y + 24 * s, s, RGB(200, 200, 200), line);
    if (tx >= 0) {
        snprintf(line, sizeof line, "TOUCH %d,%d", tx, ty);
        capk_text(c, 4 * s, y + 36 * s, s, RGB(200, 200, 200), line);
        capk_circle(c, tx, ty, 14 * s, down ? RGB(255, 180, 40) : RGB(120, 90, 30));
    }

    /* footer: shrink the scale until it fits the width */
    const char *foot = "NO JAVA. NO DEX. NO GRADLE.";
    int fs = s;
    while (fs > 1 && capk_text_width(fs, foot) > c->w - 8 * s) fs--;
    capk_text(c, 4 * s, c->h - a->safe_bottom - 10 * fs, fs, RGB(120, 130, 160), foot);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    tx = (int)AMotionEvent_getX(e, 0);
    ty = (int)AMotionEvent_getY(e, 0);
    if (action == AMOTION_EVENT_ACTION_DOWN) { down = 1; kept.taps++; }
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) down = 0;
    capk_redraw(a);
    return 1;
}
