/* fonts: text in the phone's own TrueType fonts (capk_font_system, runtime/font.c), lower case,
 * accents, Greek and Cyrillic included. SANS, SERIF and MONO pick the font, - and + its size;
 * TYPE (or a tap on the page) brings up the keyboard, and the text typed shows in place of the
 * samples until CLEAR. The buttons and labels stay in the 5x7 font, as in every capk app. */
#include "capk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_TEXT 2000
#define MIN_DP 8
#define MAX_DP 72

static const char *const family[3] = { "sans-serif", "serif", "monospace" };
static const char *const sample =
    "The quick brown fox jumps over the lazy dog.\n"
    "Ångström, naïve café, Straße, œuvre, Æsir.\n"
    "Ελληνικά: Γειά σου κόσμε. Кириллица: Привет, мир!\n"
    "0123456789 (){}[]<> @#$%&*+-=/?!";

#define MAGIC 0x666e7431u           /* "fnt1": change with the layout */
static struct {
    uint32_t magic;
    int font;                         /* 0..2, into family */
    int dp;                           /* the text's size */
} kept;

static capk_font *fonts[3];
static char text[MAX_TEXT + 1];       /* typed, kept in the file "text.txt" */
static size_t len;
static int logged = -1;               /* the font and size last logged, font * 1000 + dp */

enum { B_SANS, B_SERIF, B_MONO, B_SMALLER, B_LARGER, B_TYPE, B_CLEAR, NBUTTONS };

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }

/* ------------------------------------------------------------------ text */

static void changed(capk_app *a)
{
    text[len] = 0;
    capk_save(a, "text.txt", text, len);
    capk_redraw(a);
}

static void insert(capk_app *a, const char *s)
{
    size_t n = strlen(s);
    if (len + n > MAX_TEXT) n = 0;
    memcpy(text + len, s, n);
    len += n;
    changed(a);
}

static void insert_char(capk_app *a, unsigned cp)
{
    char u[5] = { 0 };
    if (cp < 0x80) u[0] = (char)cp;
    else if (cp < 0x800) { u[0] = (char)(0xc0 | cp >> 6); u[1] = (char)(0x80 | (cp & 0x3f)); }
    else if (cp < 0x10000) {
        u[0] = (char)(0xe0 | cp >> 12); u[1] = (char)(0x80 | (cp >> 6 & 0x3f));
        u[2] = (char)(0x80 | (cp & 0x3f));
    } else {
        u[0] = (char)(0xf0 | cp >> 18); u[1] = (char)(0x80 | (cp >> 12 & 0x3f));
        u[2] = (char)(0x80 | (cp >> 6 & 0x3f)); u[3] = (char)(0x80 | (cp & 0x3f));
    }
    insert(a, u);
}

static void delete_char(capk_app *a)
{
    if (!len) return;
    do len--; while (len && ((unsigned char)text[len] & 0xc0) == 0x80);
    changed(a);
}

static void on_text(capk_app *a, const char *utf8) { insert(a, utf8); }

/* ------------------------------------------------------------------ layout */

static int bar_h(capk_app *a) { return capk_dp(a, 48); }
static capk_box theme_box(capk_app *a)          /* in the bar, on the right */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 6), w = CAPK_THEME_W * scale(a);
    capk_box b = { s.x + s.w - w - capk_dp(a, 12), s.y + m, w, bar_h(a) - 2 * m };
    return b;
}
/* the fonts in a row of three, then -, +, TYPE and CLEAR in a row of four */
static capk_box button(capk_app *a, int i)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 12), gap = capk_dp(a, 8), h = capk_dp(a, 44);
    int row = i < B_SMALLER ? 0 : 1;
    capk_box r = { s.x + m, s.y + bar_h(a) + m + row * (h + gap), s.w - 2 * m, h };
    return row ? capk_cell(r, i - B_SMALLER, 4, gap) : capk_cell(r, i, 3, gap);
}
static capk_box page(capk_app *a)                /* under the buttons, above the keyboard */
{
    capk_box s = capk_safe(a), last = button(a, B_CLEAR);
    int m = capk_dp(a, 12), y = last.y + last.h + m, bottom = s.y + s.h - m;
    if (a->keyboard_up && a->height - a->keyboard_height - m < bottom)
        bottom = a->height - a->keyboard_height - m;
    capk_box b = { s.x + m, y, s.w - 2 * m, bottom - y };
    return b;
}

/* ------------------------------------------------------------------ app */

void app_init(capk_app *a)
{
    if (!capk_keep(a, &kept, sizeof kept) || kept.magic != MAGIC || kept.font < 0 ||
        kept.font > 2 || kept.dp < MIN_DP || kept.dp > MAX_DP) {
        kept.magic = MAGIC;
        kept.font = 0;
        kept.dp = 18;
    }
    for (int i = 0; i < 3; i++) fonts[i] = capk_font_system(family[i]);
    size_t n;
    char *s = capk_load(a, "text.txt", &n);
    if (s && n <= MAX_TEXT) { memcpy(text, s, n); len = n; text[len] = 0; }
    free(s);
}

/* the colors, light and dark */
typedef struct { uint32_t bg, bar, bar_key, key, key_on, key_ink, page, ink, info; } palette;
static const palette light = {
    RGB(238, 232, 226), RGB(150, 44, 64), RGB(172, 70, 88), RGB(218, 208, 202),
    RGB(150, 44, 64), RGB(40, 30, 34), RGB(255, 252, 246), RGB(28, 24, 26), RGB(120, 106, 110),
};
static const palette dark = {
    RGB(26, 20, 22), RGB(110, 30, 46), RGB(136, 50, 66), RGB(56, 44, 48),
    RGB(170, 60, 80), RGB(236, 226, 228), RGB(40, 32, 34), RGB(240, 232, 226), RGB(150, 136, 140),
};

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), m = capk_dp(a, 12);
    capk_clear(c, p->bg);
    int under = a->dark ? 0 : a->safe_top;    /* light: the status bar's dark icons on bg */
    capk_rect(c, 0, under, c->w, a->safe_top + bar_h(a) - under, p->bar);
    capk_text(c, a->safe_left + m, a->safe_top + (bar_h(a) - 7 * s) / 2, s, RGB(255, 255, 255),
              "FONTS");
    capk_theme_button(c, a, theme_box(a), s, p->bar_key, RGB(255, 255, 255));

    static const char *const names[NBUTTONS] = { "SANS", "SERIF", "MONO", "-", "+", "TYPE",
                                                 "CLEAR" };
    for (int i = 0; i < NBUTTONS; i++) {
        const char *name = names[i];
        if (i == B_TYPE && a->keyboard_up) name = "DONE";
        int on = i == kept.font;
        if (i == B_CLEAR && !len) continue;
        capk_box b = button(a, i);
        capk_button(c, b, capk_text_fit(s, 1, b.w - capk_dp(a, 8), name), on ? p->key_on : p->key,
                    on ? RGB(255, 255, 255) : p->key_ink, name);
    }

    capk_box pg = page(a);
    capk_rect(c, pg.x, pg.y, pg.w, pg.h, p->page);
    capk_box in = capk_inset(pg, capk_dp(a, 12));
    /* the font and size, small in 5x7, then the text in the font */
    char caption[64];
    int ss = capk_dp(a, 1.5f);
    snprintf(caption, sizeof caption, "%s, %d DP", family[kept.font], kept.dp);
    capk_text(c, in.x, in.y, ss, p->info, caption);
    in.y += 12 * ss;
    in.h -= 12 * ss;
    capk_font *f = fonts[kept.font];
    if (!f) {
        capk_text_wrap(c, in, s, p->ink, "NO TRUETYPE FONT FOR THIS FAMILY", NULL, NULL);
        return;
    }
    int px = capk_dp(a, (float)kept.dp), cx, cy;
    int64_t t0 = now_ns();
    capk_font_wrap(c, f, in, px, p->ink, len ? text : sample, &cx, &cy);
    if (len || a->keyboard_up)                 /* the cursor after the typed text */
        capk_rect(c, len ? cx : in.x, cy, capk_dp(a, 2), capk_font_line(f, px), p->key_on);
    else {                                     /* the first line again, smaller and larger */
        static const int sizes[2] = { 12, 36 };
        int y = cy + capk_font_line(f, px) * 3 / 2;
        for (int i = 0; i < 2; i++) {
            int spx = capk_dp(a, (float)sizes[i]);
            capk_box b = { in.x, y, in.w, in.y + in.h - y };
            capk_font_wrap(c, f, b, spx, p->ink, "The quick brown fox jumps over the lazy dog.",
                           NULL, &y);
            y += capk_font_line(f, spx) * 3 / 2;
        }
    }
    if (logged != kept.font * 1000 + kept.dp) {
        logged = kept.font * 1000 + kept.dp;
        LOGI("fonts: %s at %ddp (%d px), %d px a line, drawn in %.1f ms", family[kept.font],
             kept.dp, px, capk_font_line(f, px), (now_ns() - t0) / 1e6);
    }
}

static void press(capk_app *a, int i)
{
    switch (i) {
    case B_SANS: case B_SERIF: case B_MONO:
        kept.font = i;
        break;
    case B_SMALLER:
        kept.dp -= kept.dp > 24 ? 4 : 2;
        if (kept.dp < MIN_DP) kept.dp = MIN_DP;
        break;
    case B_LARGER:
        kept.dp += kept.dp >= 24 ? 4 : 2;
        if (kept.dp > MAX_DP) kept.dp = MAX_DP;
        break;
    case B_TYPE:
        capk_keyboard(a, !a->keyboard_up, on_text);
        break;
    case B_CLEAR:
        len = 0;
        changed(a);
        break;
    }
    capk_redraw(a);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        int code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
        if (code == AKEYCODE_BACK) {               /* back hides the keyboard first */
            if (!a->keyboard_up) return 0;
            if (action == AKEY_EVENT_ACTION_UP) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
            return 1;
        }
        if (action != AKEY_EVENT_ACTION_DOWN) return 0;
        int ch = capk_key_char(a, e);
        if (code == AKEYCODE_DEL) delete_char(a);
        else if (code == AKEYCODE_ENTER) insert_char(a, '\n');
        else if (ch >= 32) insert_char(a, (unsigned)ch);
        else return 0;
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION
        || (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
    for (int i = 0; i < NBUTTONS; i++)
        if ((i != B_CLEAR || len) && capk_inside(button(a, i), x, y)) { press(a, i); return 1; }
    if (capk_inside(page(a), x, y)) { press(a, B_TYPE); return 1; }
    return 0;
}
