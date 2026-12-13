/* pad: a scratch pad for one piece of text, and a tour of the JNI helpers (runtime/jni.c).
 * Tap the text to bring up the on-screen keyboard (its text comes to on_text, accents and
 * emoji included), or type on a hardware one (key events, capk_key_char). COPY and PASTE
 * use the clipboard, OPEN shows the text as a web address in the browser, BUZZ vibrates.
 * The text is saved after every change. The 5x7 font has no lowercase letters and nothing
 * beyond ASCII, so those show as capitals and as a '?' in another color. */
#include "capk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TEXT 2000                  /* bytes of UTF-8 */
static char text[MAX_TEXT + 1];
static size_t len;
static char status[96] = "TAP THE TEXT TO TYPE";
static int last_code = -1, last_char;
static int keyboard_up;

enum { B_KEYS, B_COPY, B_PASTE, B_OPEN, B_BUZZ, B_CLEAR, NBUTTONS };
static const char *labels[NBUTTONS] = { "KEYBOARD", "COPY", "PASTE", "OPEN", "BUZZ", "CLEAR" };

static float dp(capk_app *a) { return (float)a->dpi / 160; }
static int px(capk_app *a, float v) { int p = (int)(v * dp(a) + 0.5f); return p > 0 ? p : 1; }
static int scale(capk_app *a) { return px(a, 2.5f); }

/* ------------------------------------------------------------------ text */

/* the code point at s[*i], moving *i past it (a bad byte is U+FFFD) */
static unsigned next_char(const char *s, size_t n, size_t *i)
{
    unsigned c = (unsigned char)s[(*i)++];
    int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (c >= 0x80 && !more) return 0xfffd;
    unsigned cp = more ? c & (0x3f >> more) : c;
    for (; more; more--) {
        if (*i >= n || ((unsigned char)s[*i] & 0xc0) != 0x80) return 0xfffd;
        cp = cp << 6 | ((unsigned char)s[(*i)++] & 0x3f);
    }
    return cp;
}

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

typedef struct { int x, y, w, h; } box;
static int inside(box b, float x, float y) { return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }

static int bar_h(capk_app *a) { return px(a, 48); }
static box text_box(capk_app *a)
{
    int m = px(a, 12), y = a->safe_top + bar_h(a) + m;
    int h = (a->height - a->safe_bottom - y) * 45 / 100;
    box b = { a->safe_left + m, y, a->width - a->safe_left - a->safe_right - 2 * m, h };
    return b;
}
static box button(capk_app *a, int i)
{
    box t = text_box(a);
    int gap = px(a, 8), w = (t.w - 2 * gap) / 3, h = px(a, 48);
    box b = { t.x + i % 3 * (w + gap), t.y + t.h + px(a, 12) + i / 3 * (h + gap), w, h };
    return b;
}

/* ------------------------------------------------------------------ app */

void app_init(capk_app *a)
{
    size_t n;
    char *saved = capk_load(a, "pad.txt", &n);
    if (saved && n <= MAX_TEXT) { memcpy(text, saved, n); len = n; text[len] = 0; }
    free(saved);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    int s = scale(a), m = px(a, 12);
    capk_clear(c, RGB(232, 236, 230));
    capk_rect(c, 0, 0, c->w, a->safe_top + bar_h(a), RGB(40, 120, 110));
    capk_text(c, a->safe_left + m, a->safe_top + (bar_h(a) - 7 * s) / 2, s, RGB(255, 255, 255), status);

    /* the text, wrapped at the box edge, with a cursor at the end */
    box t = text_box(a);
    capk_rect(c, t.x, t.y, t.w, t.h, keyboard_up ? RGB(255, 255, 250) : RGB(250, 250, 244));
    int cw = 6 * s, lh = 10 * s, x = t.x + m, y = t.y + m;
    for (size_t i = 0; i < len && y + 7 * s <= t.y + t.h - m;) {
        unsigned cp = next_char(text, len, &i);
        if (cp == '\n') { x = t.x + m; y += lh; continue; }
        if (x + cw > t.x + t.w - m) { x = t.x + m; y += lh; }
        if (y + 7 * s > t.y + t.h - m) break;
        char g[2] = { (char)(cp == 'x' ? 'X' : cp >= 32 && cp < 127 ? cp : '?'), 0 };
        capk_text(c, x, y, s, cp < 127 ? RGB(30, 34, 40) : RGB(200, 80, 60), g);
        x += cw;
    }
    if (y + 7 * s <= t.y + t.h - m) capk_rect(c, x, y - s, s, 9 * s, RGB(230, 90, 60));

    for (int i = 0; i < NBUTTONS; i++) {
        box b = button(a, i);
        int on = i == B_KEYS && keyboard_up;
        capk_rect(c, b.x, b.y, b.w, b.h, on ? RGB(40, 120, 110) : RGB(205, 212, 206));
        capk_text(c, b.x + (b.w - capk_text_width(s, labels[i])) / 2, b.y + (b.h - 7 * s) / 2, s,
                  on ? RGB(255, 255, 255) : RGB(30, 34, 40), labels[i]);
    }

    /* what the helpers report */
    char line[96];
    int ly = button(a, NBUTTONS - 1).y + bar_h(a) + 2 * m;
    if (last_code >= 0) {
        snprintf(line, sizeof line, "KEY %d -> U+%04X", last_code, (unsigned)last_char);
        capk_text(c, t.x, ly, s, RGB(80, 86, 94), line);
    }
    snprintf(line, sizeof line, "INSETS T %d B %d L %d R %d", a->safe_top, a->safe_bottom,
             a->safe_left, a->safe_right);
    capk_text(c, t.x, ly + lh, s, RGB(80, 86, 94), line);
    snprintf(line, sizeof line, "%zu OF %d BYTES", len, MAX_TEXT);
    capk_text(c, t.x, ly + 2 * lh, s, RGB(80, 86, 94), line);
}

/* text from the on-screen keyboard */
static void on_text(capk_app *a, const char *utf8)
{
    insert(a, utf8);
    snprintf(status, sizeof status, "TYPED %zu BYTES", strlen(utf8));
}

static void press(capk_app *a, int i)
{
    switch (i) {
    case B_KEYS:
        keyboard_up = !keyboard_up;
        capk_keyboard(a, keyboard_up, on_text);
        break;
    case B_COPY:
        if (capk_clipboard_set(a, text)) { snprintf(status, sizeof status, "COPY FAILED"); break; }
        snprintf(status, sizeof status, "COPIED %zu BYTES", len);
        capk_toast(a, "Copied from C Pad");
        break;
    case B_PASTE: {
        char *s = capk_clipboard_get(a);
        if (s) { insert(a, s); snprintf(status, sizeof status, "PASTED %zu BYTES", strlen(s)); }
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
            if (!keyboard_up) return 0;
            if (action == AKEY_EVENT_ACTION_UP) { keyboard_up = 0; capk_keyboard(a, 0, NULL); capk_redraw(a); }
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
    if (inside(text_box(a), x, y)) { press(a, B_KEYS); return 1; }
    for (int i = 0; i < NBUTTONS; i++)
        if (inside(button(a, i), x, y)) { press(a, i); return 1; }
    return 0;
}
