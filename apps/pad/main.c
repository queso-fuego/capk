/* pad: a scratch pad for one piece of text, and a tour of the JNI helpers (runtime/jni.c).
 * Tap the text to bring up the on-screen keyboard (its text comes to on_text, accents and
 * emoji included), or type on a hardware one (key events, capk_key_char). COPY and PASTE
 * use the clipboard, OPEN shows the text as a web address in the browser, BUZZ vibrates.
 * The text is saved after every change. The 5x7 font has no lowercase letters and nothing
 * beyond ASCII, so those show as capitals and as hollow boxes. */
#include "capk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TEXT 2000                  /* bytes of UTF-8 */
static char text[MAX_TEXT + 1];
static size_t len;
static char status[96] = "TAP THE TEXT TO TYPE";
static int last_code = -1, last_char;

enum { B_KEYS, B_COPY, B_PASTE, B_OPEN, B_BUZZ, B_CLEAR, NBUTTONS };
static const char *labels[NBUTTONS] = { "KEYBOARD", "COPY", "PASTE", "OPEN", "BUZZ", "CLEAR" };

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }

/* ------------------------------------------------------------------ text */

static void changed(capk_app *a)
{
    text[len] = 0;
    if (capk_save(a, "pad.txt", text, len)) snprintf(status, sizeof status, "CANNOT SAVE");
    capk_redraw(a);
}

static void insert(capk_app *a, const char *s)
{
    size_t n = strlen(s);
    if (len + n > MAX_TEXT) { snprintf(status, sizeof status, "FULL"); n = 0; }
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

/* ------------------------------------------------------------------ layout */

static int bar_h(capk_app *a) { return capk_dp(a, 48); }
static capk_box text_box(capk_app *a)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 12), y = s.y + bar_h(a) + m;
    capk_box b = { s.x + m, y, s.w - 2 * m, (s.y + s.h - y) * 45 / 100 };
    return b;
}
static capk_box theme_box(capk_app *a)          /* in the bar, on the right */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 6), w = CAPK_THEME_W * scale(a);
    capk_box b = { s.x + s.w - w - capk_dp(a, 12), s.y + m, w, bar_h(a) - 2 * m };
    return b;
}
static capk_box button(capk_app *a, int i)       /* two rows of three under the text */
{
    capk_box t = text_box(a);
    int gap = capk_dp(a, 8), h = capk_dp(a, 48);
    capk_box row = { t.x, t.y + t.h + capk_dp(a, 12) + i / 3 * (h + gap), t.w, h };
    return capk_cell(row, i % 3, 3, gap);
}

/* ------------------------------------------------------------------ app */

void app_init(capk_app *a)
{
    size_t n;
    char *saved = capk_load(a, "pad.txt", &n);
    if (saved && n <= MAX_TEXT) { memcpy(text, saved, n); len = n; text[len] = 0; }
    free(saved);
}

/* the colors, light and dark */
typedef struct { uint32_t bg, bar, bar_key, page, page_on, ink, key, info; } palette;
static const palette light = {
    RGB(232, 236, 230), RGB(40, 120, 110), RGB(60, 145, 134), RGB(250, 250, 244),
    RGB(255, 255, 250), RGB(30, 34, 40), RGB(205, 212, 206), RGB(80, 86, 94),
};
static const palette dark = {
    RGB(22, 26, 26), RGB(28, 84, 78), RGB(44, 108, 100), RGB(36, 42, 42),
    RGB(44, 52, 52), RGB(225, 232, 228), RGB(52, 60, 58), RGB(140, 150, 150),
};

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), m = capk_dp(a, 12), lh = CAPK_LINE * s;
    capk_clear(c, p->bg);
    int under = a->dark ? 0 : a->safe_top;    /* light: the status bar's dark icons on bg */
    capk_rect(c, 0, under, c->w, a->safe_top + bar_h(a) - under, p->bar);
    capk_box th = theme_box(a);
    int sx = a->safe_left + m, ss = capk_text_fit(s, 1, th.x - m - sx, status);
    capk_text(c, sx, a->safe_top + (bar_h(a) - 7 * ss) / 2, ss, RGB(255, 255, 255), status);
    capk_theme_button(c, a, th, s, p->bar_key, RGB(255, 255, 255));

    /* the text, wrapped, with a cursor after it if it all fits */
    capk_box t = text_box(a), in = capk_inset(t, m);
    capk_rect(c, t.x, t.y, t.w, t.h, a->keyboard_up ? p->page_on : p->page);
    int x, y;
    if (!*capk_text_wrap(c, in, s, p->ink, text, &x, &y)) {
        if (x + s > in.x + in.w) { x = in.x; y += lh; }
        if (y + 7 * s <= in.y + in.h) capk_rect(c, x, y - s, s, 9 * s, RGB(230, 90, 60));
    }

    for (int i = 0; i < NBUTTONS; i++) {
        int on = i == B_KEYS && a->keyboard_up;
        capk_button(c, button(a, i), s, on ? p->bar : p->key, on ? RGB(255, 255, 255) : p->ink,
                    labels[i]);
    }

    /* what the helpers report */
    char line[96];
    int ly = button(a, NBUTTONS - 1).y + bar_h(a) + 2 * m;
    if (last_code >= 0) {
        snprintf(line, sizeof line, "KEY %d -> U+%04X", last_code, (unsigned)last_char);
        capk_text(c, t.x, ly, s, p->info, line);
    }
    snprintf(line, sizeof line, "INSETS T %d B %d L %d R %d", a->safe_top, a->safe_bottom,
             a->safe_left, a->safe_right);
    capk_text(c, t.x, ly + lh, s, p->info, line);
    snprintf(line, sizeof line, "KEYBOARD %d", a->keyboard_height);
    capk_text(c, t.x, ly + 2 * lh, s, p->info, line);
    snprintf(line, sizeof line, "%zu OF %d BYTES", len, MAX_TEXT);
    capk_text(c, t.x, ly + 3 * lh, s, p->info, line);
}

/* text from the on-screen keyboard */
static void on_text(capk_app *a, const char *utf8)
{
    insert(a, utf8);
    size_t n = strlen(utf8);
    snprintf(status, sizeof status, "TYPED %zu BYTE%s", n, n == 1 ? "" : "S");
}

static void press(capk_app *a, int i)
{
    switch (i) {
    case B_KEYS:
        capk_keyboard(a, !a->keyboard_up, on_text);
        break;
    case B_COPY:
        if (capk_clipboard_set(a, text)) { snprintf(status, sizeof status, "COPY FAILED"); break; }
        snprintf(status, sizeof status, "COPIED %zu BYTE%s", len, len == 1 ? "" : "S");
        capk_toast(a, "Copied from C Pad");
        break;
    case B_PASTE: {
        char *s = capk_clipboard_get(a);
        if (s) {
            size_t n = strlen(s);
            insert(a, s);
            snprintf(status, sizeof status, "PASTED %zu BYTE%s", n, n == 1 ? "" : "S");
        }
        else snprintf(status, sizeof status, "CLIPBOARD EMPTY");
        free(s);
        break;
    }
    case B_OPEN: {
        char url[MAX_TEXT + 16];
        snprintf(url, sizeof url, "%s%s", strstr(text, "://") ? "" : "https://", text);
        if (!len) snprintf(status, sizeof status, "TYPE AN ADDRESS FIRST");
        else if (capk_open_url(a, url)) capk_toast(a, "No app opens that address");
        break;
    }
    case B_BUZZ:
        snprintf(status, sizeof status, "%s", capk_vibrate(a, 80) ? "NO VIBRATION" : "BZZT");
        break;
    case B_CLEAR:
        len = 0;
        snprintf(status, sizeof status, "CLEARED");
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
        if (action == AKEY_EVENT_ACTION_MULTIPLE) {
            snprintf(status, sizeof status, "IGNORED TEXT FROM THE KEYBOARD");
            capk_redraw(a);
            return 1;
        }
        if (action != AKEY_EVENT_ACTION_DOWN) return 0;
        last_code = code;
        last_char = capk_key_char(a, e);
        if (code == AKEYCODE_DEL) delete_char(a);
        else if (code == AKEYCODE_ENTER) insert_char(a, '\n');
        else if (last_char >= 32) insert_char(a, (unsigned)last_char);
        else { capk_redraw(a); return 0; }
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION
        || (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (capk_inside(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return 1; }
    if (capk_inside(text_box(a), x, y)) { press(a, B_KEYS); return 1; }
    for (int i = 0; i < NBUTTONS; i++)
        if (capk_inside(button(a, i), x, y)) { press(a, i); return 1; }
    return 0;
}
