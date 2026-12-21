/* The phone that the tests of whole apps run on: its fonts, its touches and keys, and a screen whose
 * pictures can be kept. Include it after check.h and the app's main.c; main sets font_path and works in
 * the folder that the pictures go to. */
#ifndef PHONE_H
#define PHONE_H
#include "../tools/png.h"
#include <android/font.h>
#include <android/font_matcher.h>
#include <stdbool.h>
#include <string.h>

int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
void capk_set_theme(capk_app *a, int theme) { a->theme = theme % 3; a->dark = a->theme == CAPK_DARK; }

static const char *font_path[2];                    /* regular, bold */
struct AFont { int bold; };
struct AFontMatcher { struct AFont font; };
static struct AFontMatcher matcher;
AFontMatcher *AFontMatcher_create(void) { return &matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)i; m->font.bold = w > 500; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text, const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)text; (void)n; (void)run;
    return &matcher.font;
}
uint16_t AFont_getWeight(const AFont *f) { return f->bold ? 700 : 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { return font_path[f->bold]; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

struct AInputEvent { float x, y; int action, key; };
int32_t AInputEvent_getType(const AInputEvent *e) { return e->key ? AINPUT_EVENT_TYPE_KEY : AINPUT_EVENT_TYPE_MOTION; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { return e->action; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)i; return e->x; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)i; return e->y; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *e) { return e->key; }
int32_t AKeyEvent_getAction(const AInputEvent *e) { return e->action; }

#ifndef LEAST_H                                     /* a button's; 1 for a list whose rows are cut at its edge */
#define LEAST_H capk_dp(&fake, 28)
#endif
static ANativeActivity activity;
static capk_app fake = { .activity = &activity, .dpi = 420 };
static capk_canvas screen;

static void size(int w, int h, int top, int bottom, int left_, int right_)
{
    fake.width = w; fake.height = h;
    fake.safe_top = top; fake.safe_bottom = bottom; fake.safe_left = left_; fake.safe_right = right_;
    free(screen.px);
    screen = (capk_canvas){ malloc((size_t)w * (size_t)h * 4), w, h, w };
}
static void upright(void) { size(1080, 2400, 120, 60, 0, 0); }

static void (*also)(void);                  /* what a test checks besides, at each draw */

/* draws, and checks that the buttons can be hit, and lie in the safe area and not on each other */
static void draw(void)
{
    capk_box safe = capk_safe(&fake), b, o;
    const char *label, *other;
    capk__ui_frame();
    memset(screen.px, 0, (size_t)screen.w * (size_t)screen.h * 4);
    app_draw(&fake, &screen);
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        if (!strncmp(label, "SELECTION", 9)) continue;      /* the runtime's handles, which may hang over an edge */
        CHECK(b.x >= safe.x && b.y >= safe.y && b.x + b.w <= safe.x + safe.w && b.y + b.h <= safe.y + safe.h,
              "%s is outside the safe area, at %dx%d", label, fake.width, fake.height);
        CHECK(b.w >= capk_dp(&fake, 32) && b.h >= LEAST_H, "%s is %dx%d, at %dx%d", label, b.w, b.h, fake.width, fake.height);
        for (int k = 0; k < i && capk__ui_drawn(k, &o, &other); k++)
            CHECK(b.x >= o.x + o.w || o.x >= b.x + b.w || b.y >= o.y + o.h || o.y >= b.y + b.h,
                  "%s lies on %s, at %dx%d", label, other, fake.width, fake.height);
    }
    if (also) also();
}
static void shot(const char *file_name)
{
    char path[512];
    draw();
    snprintf(path, sizeof path, "%s.png", file_name);
    if (png_write(path, screen.px, screen.w, screen.h, screen.stride, 0)) perror(path);
}
#endif
