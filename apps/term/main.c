/* term: a terminal, with Android's own shell in it. vt.c makes a grid of cells of what the shell writes,
 * shell.c runs it, glyphs.c draws lines and blocks.
 * A tap brings the keyboard up; under the text are the keys that it lacks, where CTRL and ALT go with the
 * next key. A drag looks back, or in a program with a screen of its own is the arrow keys, or the wheel; two
 * fingers, or A- and A+, change the size. A long press picks a word, and then its ends can be moved.
 * The shell runs on while the app is in the background, until Android needs the memory. */
#include "capk.h"
#include "glyphs.h"
#include "shell.h"
#include "vt.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static capk_app *app;
static vt term;
static int opened;                              /* term has its memory */
static int over;                                /* the shell has ended: a key starts another */

static struct saved { float dp; } kept = { 13 };        /* term.state: the size of the text */
#define LEAST_DP 6
#define MOST_DP 32

static capk_font *mono, *styled[4], *others[2];        /* styled: 1 bold, 2 italic */
static int cw, ch;                              /* a cell */
static float y_at;                              /* how far down the list of all rows the view is, in pixels */
static int follow = 1;                          /* it is at the end, and stays there */
static int64_t y_from;                          /* the number of the list's first row */
static capk_scroll scroll;

/* ------------------------------------------------------------------ colors */

typedef struct { uint32_t bg, ink, bar, bar_key, key, key_on, key_ink, cursor, pick, ansi[16]; } palette;
static const palette dark = {
    0x14171c, 0xd8dce4, 0x1f242c, 0x323a46, 0x2a303a, 0x3f7f5c, 0xd8dce4, 0x7fd8a4, 0x34506e,
    { 0x2a2e37, 0xf0616d, 0x8cc570, 0xe6b450, 0x5fa8f5, 0xc98ae8, 0x4fc1c4, 0xc8ccd4,
      0x6b7382, 0xff7b86, 0xa5dc86, 0xffd173, 0x82c0ff, 0xdeb0ff, 0x74dcde, 0xffffff },
};
static const palette light = {
    0xfafaf7, 0x24292f, 0xe4e7e2, 0xd0d5ce, 0xdde1da, 0x8fd0aa, 0x24292f, 0x2f8f5b, 0xb5d3f3,
    { 0x2b2f36, 0xb8212f, 0x2f7a1f, 0x8a5a00, 0x1d5fc4, 0x8a35b0, 0x0f7278, 0xd0d3d8,
      0x6a707a, 0xd43b48, 0x3f9130, 0xa87400, 0x3b7be0, 0xa850cf, 0x1c8c93, 0xffffff },
};
static const palette *colors(const capk_app *a) { return a->dark ? &dark : &light; }

/* 0xRRGGBB as a pixel */
static uint32_t px(uint32_t rgb) { return RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

static uint32_t rgb_of(const palette *p, uint32_t color, uint32_t none)
{
    static const uint8_t step[] = { 0, 95, 135, 175, 215, 255 };
    uint32_t i = color & 255;
    if (!color) return none;
    if (color & VT_RGB) return color & 0xffffff;
    if (i < 16) return p->ansi[i];
    if (i >= 232) return (8 + (i - 232) * 10) * 0x010101u;
    i -= 16;
    return (uint32_t)step[i / 36] << 16 | (uint32_t)step[i / 6 % 6] << 8 | step[i % 6];
}
static int luma(uint32_t c) { return (int)((c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255)) / 10; }
static uint32_t halfway(uint32_t a, uint32_t b) { return (a >> 1 & 0x7f7f7f) + (b >> 1 & 0x7f7f7f); }

typedef struct { uint32_t ink, paper; } look;
static look look_of(const palette *p, const vt_cell *c)
{
    uint32_t ink = term.reverse ? p->bg : p->ink, paper = term.reverse ? p->ink : p->bg;
    look l = { rgb_of(p, c->fg, ink), rgb_of(p, c->bg, paper) };
    if (c->ch & VT_INVERSE) l = (look){ l.paper, l.ink };
    if (c->ch & VT_DIM) l.ink = halfway(l.ink, l.paper);
    /* a color chosen for a screen of the other kind, white on white say, is made to show */
    if (c->fg && !(c->ch & VT_HIDDEN) && abs(luma(l.ink) - luma(l.paper)) < 40)
        l.ink = halfway(l.ink, luma(l.paper) > 128 ? 0 : 0xffffff);
    if (c->ch & VT_HIDDEN) l.ink = l.paper;
    return l;
}

/* ------------------------------------------------------------------ layout */

enum { K_ESC, K_SLASH, K_DASH, K_BAR, K_HOME, K_UP, K_END, K_PGUP,
       K_TAB, K_CTRL, K_ALT, K_TILDE, K_LEFT, K_DOWN, K_RIGHT, K_PGDN, NKEYS };
static const char *const key_name[NKEYS] = { "ESC", "/", "-", "|", "HOME", "UP", "END", "PGUP",
                                             "TAB", "CTRL", "ALT", "~", "LEFT", "DOWN", "RIGHT", "PGDN" };
static const uint8_t key_code[NKEYS] = { VT_ESC, 0, 0, 0, VT_HOME, VT_UP, VT_END, VT_PGUP,
                                         VT_TABKEY, 0, 0, 0, VT_LEFT, VT_DOWN, VT_RIGHT, VT_PGDN };
enum { B_LESS, B_MORE, B_COPY, B_PASTE, B_DONE };

static int picking(void);
static int scale(const capk_app *a) { return capk_dp(a, 2); }
static int one_row(const capk_app *a) { return capk_safe(a).w >= capk_dp(a, 620); }
static int bar_h(const capk_app *a)             /* a keyboard over a screen lying down leaves no room for it */
{
    return capk_bottom(a) - a->safe_top >= capk_dp(a, 220) || picking() ? capk_dp(a, 44) : 0;
}
static capk_box keys_box(const capk_app *a)
{
    capk_box s = capk_safe(a);
    int h = capk_dp(a, one_row(a) ? 38 : 76), end = capk_bottom(a);
    return (capk_box){ s.x, end - h, s.w, h };
}
static capk_box key_box(const capk_app *a, int i)
{
    capk_box k = capk_inset(keys_box(a), capk_dp(a, 2));
    if (one_row(a)) return capk_cell(k, i, NKEYS, capk_dp(a, 3));
    int h = (k.h - capk_dp(a, 3)) / 2;
    return capk_cell((capk_box){ k.x, k.y + i / 8 * (h + capk_dp(a, 3)), k.w, h }, i % 8, 8, capk_dp(a, 3));
}
static capk_box theme_box(const capk_app *a)
{
    return capk_theme_box(a, scale(a), bar_h(a), capk_dp(a, 6), capk_dp(a, 6));
}
/* A- and A+, or while text is picked COPY, PASTE and DONE */
static capk_box bar_button(const capk_app *a, int i)
{
    int h = bar_h(a) - 2 * capk_dp(a, 6), gap = capk_dp(a, 6), y = a->safe_top + capk_dp(a, 6);
    if (i >= B_COPY) {
        int w = capk_dp(a, 64);
        return (capk_box){ a->safe_left + gap + (i - B_COPY) * (w + gap), y, w, h };
    }
    int w = capk_dp(a, 40), right = theme_box(a).x - gap;
    return (capk_box){ right - (2 - i) * w - (1 - i) * gap, y, w, h };
}
static capk_box view_box(const capk_app *a)
{
    int y = a->safe_top + bar_h(a), pad = capk_dp(a, 4);
    capk_box s = capk_safe(a), v = { s.x + pad, y, s.w - 2 * pad, keys_box(a).y - y };
    if (v.h < 1) v.h = 1;
    if (v.w < 1) v.w = 1;
    return v;
}

static void measure(const capk_app *a)          /* the cell, in the size that is set */
{
    int size = capk_dp(a, kept.dp);
    cw = mono ? (capk_font_advance(mono, size, 'M') + 32) / 64 : capk_font_width(NULL, size, "MM") - capk_font_width(NULL, size, "M");
    if (cw < 1) cw = 1;
    ch = capk_font_line(mono, size);
    if (ch < 1) ch = 1;
}

/* ------------------------------------------------------------------ the shell */

/* the rows that there are, history and screen, are a list; how far down it the view can be */
static int history(void) { return term.page[term.alt].hist; }
static int most(void)
{
    int below = term.rows * ch - view_box(app).h;
    return history() * ch + (below > 0 ? below : 0);
}
static int row_y(int64_t number)                /* where a row of that number is on the screen */
{
    return view_box(app).y + (int)((number - term.total + history()) * ch) - (int)y_at;
}

static void to_shell(const char *s, size_t n) { if (n) shell_write(s, n); }
static void answered(void *user, const char *s, size_t n) { (void)user; to_shell(s, n); }

static void on_out(const char *s, size_t n)
{
    static unsigned rung;
    vt_put(&term, s, n);
    /* looking at what was before, the user goes on seeing it, for as long as it is there */
    int64_t from = term.total - history();
    if (!follow) y_at -= (float)(from - y_from) * (float)ch;
    y_from = from;
    if (term.bells != rung) { rung = term.bells; capk_vibrate(app, 25); }
    capk_redraw(app);
}

static void say(const char *s) { on_out(s, strlen(s)); }

static void on_ended(int status)
{
    char s[120];
    LOGI("term: the shell has ended, %d", status);
    over = 1;
    snprintf(s, sizeof s, "\033[?1049l\033[?1000l\033[?25l\033[0m\r\n[The shell has ended (%d). A key starts another.]\r\n", status);
    say(s);
}

/* What the shell reads as it starts is the user's to change; at first, a prompt that leaves room on a phone */
static void first_shrc(void)
{
    static const char text[] = "# The shell reads this when it starts.\n"
                               "[ -r /system/etc/mkshrc ] && . /system/etc/mkshrc\n"
                               "PS1='${PWD/#$HOME/\\~} $ '\n";
    size_t n;
    char *has = capk_load(app, ".shrc", &n);
    if (!has && capk_save(app, ".shrc", text, sizeof text - 1)) LOGE("term: cannot write .shrc");
    free(has);
}

static void start_shell(void)
{
    char s[200];
    first_shrc();
    over = 0;
    vt_reset(&term);
    if (!shell_start(app->activity->internalDataPath, term.cols, term.rows, on_out, on_ended)) return;
    over = 1;
    snprintf(s, sizeof s, "[No shell: %s. A key tries again.]\r\n", strerror(errno));
    say(s);
}

/* Every key and paste comes by here: it shows the screen's end, and gives an ended shell a successor */
static void type(const char *s, size_t n)
{
    if (over) {
        say("\033[2J\033[H");
        start_shell();
        return;
    }
    scroll = (capk_scroll){ 0 };
    follow = 1;
    to_shell(s, n);
    capk_redraw(app);
}

/* The size follows the window and the keyboard, but only once they have come to rest: for each one the shell
   is told, and draws its line again. */
static int want_cols, want_rows;
static capk_timer resting;
static void unpick(void);
static void on_rest(void *data)
{
    (void)data;
    if (want_cols != term.cols) unpick();       /* its rows are others now */
    if (vt_resize(&term, want_cols, want_rows)) { LOGE("term: no memory for %d x %d", want_cols, want_rows); return; }
    shell_size(term.cols, term.rows);
    y_from = term.total - history();
    LOGI("term: %d x %d", term.cols, term.rows);
    capk_redraw(app);
}
static void fit(capk_app *a)
{
    capk_box v = view_box(a);
    measure(a);
    int cols = v.w / cw, rows = v.h / ch;
    cols = cols < 2 ? 2 : cols > VT_MAX_COLS ? VT_MAX_COLS : cols;
    rows = rows < 1 ? 1 : rows > VT_MAX_ROWS ? VT_MAX_ROWS : rows;
    if (!opened) {
        term.send = answered;
        if (vt_open(&term, cols, rows)) return;
        opened = 1;
        want_cols = cols;
        want_rows = rows;
        start_shell();
    }
    if (cols == want_cols && rows == want_rows) return;
    want_cols = cols;
    want_rows = rows;
    capk_timer_start(&resting, 80, on_rest, NULL);
}

/* ------------------------------------------------------------------ keys */

static int held;                                /* CTRL and ALT, tapped, go with the next key */

static void press_key(int key, int mods)
{
    char s[VT_KEY];
    type(s, (size_t)vt_key(&term, key, mods | held, s));
    held = 0;
}
static void press_char(unsigned cp, int mods)
{
    char s[VT_KEY];
    mods |= held;
    held = 0;
    if (cp == '\n') press_key(VT_ENTER, mods);
    else type(s, (size_t)vt_char(cp, mods, s));
}

/* The on-screen keyboard types into a text that is always empty, and what it types goes on to the shell. As
   for a web address, it then corrects and suggests nothing. */
static char nothing[8];
static void typed(capk_app *a, int from, int to, const char *s, int pasted);
static void no_rows(capk_app *a);
static capk_edit field = { .text = nothing, .size = sizeof nothing, .address = 1, .box = NULL, .replace = typed, .layout = no_rows };
static void no_rows(capk_app *a) { (void)a; field.nrows = 0; }
static void typed(capk_app *a, int from, int to, const char *s, int pasted)
{
    (void)a; (void)from; (void)to; (void)pasted;
    if (!held && !over && !strchr(s, '\n')) type(s, strlen(s));
    else while (*s) { unsigned cp = capk_utf8_next(&s); press_char(cp, 0); }
    *nothing = 0;
    field.cur = field.sel = 0;
}

static void paste(void)
{
    char *s = capk_clipboard_get(app);
    size_t n = 0;
    char *p = s && *s ? vt_paste(&term, s, &n) : NULL;
    if (p) type(p, n);
    else capk_toast(app, "Nothing to paste");
    free(s);
    free(p);
}

static int repeating = -1;
static capk_timer repeat;
static void on_repeat(void *data)
{
    (void)data;
    if (repeating < 0) return;
    press_key(key_code[repeating], 0);
    capk_timer_start(&repeat, 50, on_repeat, NULL);
}
static void key_down(int i)
{
    static const char chars[NKEYS] = { [K_SLASH] = '/', [K_DASH] = '-', [K_BAR] = '|', [K_TILDE] = '~' };
    if (i == K_CTRL) held ^= VT_CTRL;
    else if (i == K_ALT) held ^= VT_ALT;
    else if (chars[i]) press_char((unsigned char)chars[i], 0);
    else press_key(key_code[i], 0);
    if (key_code[i] && i != K_ESC) { repeating = i; capk_timer_start(&repeat, 400, on_repeat, NULL); }
    capk_redraw(app);
}

static int hardware_key(capk_app *a, const AInputEvent *e)
{
    static const struct { int code, key; } special[] = {
        { AKEYCODE_DPAD_UP, VT_UP }, { AKEYCODE_DPAD_DOWN, VT_DOWN }, { AKEYCODE_DPAD_LEFT, VT_LEFT },
        { AKEYCODE_DPAD_RIGHT, VT_RIGHT }, { AKEYCODE_MOVE_HOME, VT_HOME }, { AKEYCODE_MOVE_END, VT_END },
        { AKEYCODE_INSERT, VT_INS }, { AKEYCODE_FORWARD_DEL, VT_DEL }, { AKEYCODE_PAGE_UP, VT_PGUP },
        { AKEYCODE_PAGE_DOWN, VT_PGDN }, { AKEYCODE_ESCAPE, VT_ESC }, { AKEYCODE_TAB, VT_TABKEY },
        { AKEYCODE_ENTER, VT_ENTER }, { AKEYCODE_NUMPAD_ENTER, VT_ENTER }, { AKEYCODE_DEL, VT_BACK },
    };
    static const struct { int code; char c; } plain[] = {
        { AKEYCODE_SPACE, ' ' }, { AKEYCODE_LEFT_BRACKET, '[' }, { AKEYCODE_RIGHT_BRACKET, ']' },
        { AKEYCODE_BACKSLASH, '\\' }, { AKEYCODE_SLASH, '/' }, { AKEYCODE_MINUS, '-' }, { AKEYCODE_COMMA, ',' },
        { AKEYCODE_PERIOD, '.' },
    };
    int code = AKeyEvent_getKeyCode(e), meta = AKeyEvent_getMetaState(e);
    if (code == AKEYCODE_BACK) {                /* closes the keyboard first */
        if (!a->keyboard_up) return 0;
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
        return 1;
    }
    int mods = (meta & AMETA_SHIFT_ON ? VT_SHIFT : 0) | (meta & AMETA_ALT_ON ? VT_ALT : 0) | (meta & AMETA_CTRL_ON ? VT_CTRL : 0);
    int key = code >= AKEYCODE_F1 && code <= AKEYCODE_F12 ? VT_F1 + code - AKEYCODE_F1 : 0;
    for (size_t i = 0; i < sizeof special / sizeof *special; i++) if (special[i].code == code) key = special[i].key;
    /* with ctrl or alt a key has no character of its own */
    unsigned c = 0;
    if (code >= AKEYCODE_A && code <= AKEYCODE_Z) c = (unsigned)((mods & VT_SHIFT ? 'A' : 'a') + code - AKEYCODE_A);
    if (code >= AKEYCODE_0 && code <= AKEYCODE_9) c = (unsigned)('0' + code - AKEYCODE_0);
    for (size_t i = 0; i < sizeof plain / sizeof *plain; i++) if (plain[i].code == code) c = (unsigned char)plain[i].c;
    if (!(mods & VT_CTRL)) {
        unsigned real = key ? 0 : (unsigned)capk_key_char(a, e);
        if (real || !(mods & VT_ALT)) c = real;
    }
    if (!key && !c) return 0;
    if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 1;
    if (key && mods == VT_SHIFT && (key == VT_PGUP || key == VT_PGDN) && !term.alt) {
        y_at += (float)((key == VT_PGUP ? -1 : 1) * view_box(a).h);
        follow = y_at >= (float)most() - 1;
        capk_redraw(a);
    } else if (key) press_key(key, mods);
    else if (mods == (VT_CTRL | VT_SHIFT) && c == 'V') paste();
    else press_char(c, mods & ~VT_SHIFT);
    return 1;
}

/* ------------------------------------------------------------------ picked text */

/* from and to, in reading order or not; rows are numbered from the first there ever was. to is past the last
   character; a place at cols is the end of the row. */
static struct place { int64_t row; int x; } pick[2];
static int picked;
static int moving;                              /* 1 + the end that a finger has */
static float grip;                              /* how far under the middle of its row, as its handle hangs there */

static int picking(void) { return picked; }
static void unpick(void) { picked = moving = 0; }
static int before(struct place a, struct place b) { return a.row < b.row || (a.row == b.row && a.x < b.x); }
static struct place first(void) { return before(pick[1], pick[0]) ? pick[1] : pick[0]; }
static struct place last(void) { return before(pick[1], pick[0]) ? pick[0] : pick[1]; }

static struct place place_at(float x, float y)
{
    capk_box v = view_box(app);
    int64_t from = term.total - history();
    struct place p = { from + (int64_t)floorf((y - (float)v.y + (float)(int)y_at) / (float)ch), (int)floorf((x - (float)v.x) / (float)cw) };
    if (p.row < from) p.row = from;
    if (p.row >= term.total + term.rows) p.row = term.total + term.rows - 1;
    if (p.x < 0) p.x = 0;
    if (p.x >= term.cols) p.x = term.cols - 1;
    return p;
}

static float down_x, down_y;
static capk_timer long_press;
static void on_long(void *data)
{
    (void)data;
    struct place p = place_at(down_x, down_y);
    int x0 = p.x, y0 = (int)(p.row - term.total), x1, y1;
    vt_word(&term, &x0, &y0, &x1, &y1);
    pick[0] = (struct place){ term.total + y0, x0 };
    pick[1] = (struct place){ term.total + y1, x1 };
    picked = 1;
    moving = 2;
    grip = 0;
    scroll.on = 0;
    capk_vibrate(app, 15);
    capk_redraw(app);
}

static void copy(void)
{
    struct place f = first(), l = last();
    char *s = vt_text(&term, f.x, (int)(f.row - term.total), l.x, (int)(l.row - term.total));
    if (!s || !*s || capk_clipboard_set(app, s)) capk_toast(app, "Nothing was copied");
    else LOGI("term: copied %zu bytes", strlen(s));
    free(s);
    unpick();
}

/* ------------------------------------------------------------------ drawing */

static void rect(capk_canvas *c, capk_box b, uint32_t rgb) { capk_rect(c, b.x, b.y, b.w, b.h, px(rgb)); }

static void draw_char(const capk_app *a, capk_canvas *c, capk_box b, const vt_cell *cell, look l)
{
    unsigned cp = cell->ch & VT_CHAR;
    if (cp && cp != ' ' && l.ink != l.paper) {
        if (glyph_draws(cp)) glyph_draw(c, b, cp, px(l.ink), px(l.paper));
        else {
            char s[5];
            s[capk_utf8_put(s, cp)] = 0;
            int size = capk_dp(a, kept.dp), y = b.y, x = b.x;
            capk_font *f = styled[(cell->ch & VT_BOLD ? 1 : 0) | (cell->ch & VT_ITALIC ? 2 : 0)];
            if (!f) f = mono;
            if (cp > 126 && !capk_font_has(f, cp))      /* from another font, in the middle, and no wider than it may be */
                for (int i = 0; i < 2; i++)
                    if (capk_font_has(others[i], cp)) {
                        int w = capk_font_width(others[i], size, s), own = size;
                        f = others[i];
                        if (w > b.w) { size = size * b.w / w; w = b.w; }
                        y += capk_font_ascent(mono, own) - capk_font_ascent(f, size);
                        x += (b.w - w) / 2;
                        break;
                    }
            capk_font_text(c, f, x, y, size, px(l.ink), s);
        }
    }
    int t = ch / 16 > 1 ? ch / 16 : 1;
    if (cell->ch & VT_UNDER) capk_rect(c, b.x, b.y + b.h - 2 * t, b.w, t, px(l.ink));
    if (cell->ch & VT_STRIKE) capk_rect(c, b.x, b.y + b.h * 55 / 100, b.w, t, px(l.ink));
}

/* c is the view alone, and its first column of pixels the first cell's */
static void draw_row(const capk_app *a, capk_canvas *c, const palette *p, int y, int top)
{
    const vt_cell *r = vt_row(&term, y);
    int64_t number = term.total + y;
    struct place f = first(), l = last();
    uint32_t base = term.reverse ? p->ink : p->bg;
    for (int x = 0, n; x < term.cols; x += n) {         /* first what is behind, in runs */
        uint32_t paper = look_of(p, &r[x]).paper;
        for (n = 1; x + n < term.cols && look_of(p, &r[x + n]).paper == paper; n++) {}
        if (paper != base) capk_rect(c, x * cw, top, n * cw, ch, px(paper));
    }
    if (picked && number >= f.row && number <= l.row) {
        int x0 = number == f.row ? f.x : 0, x1 = number == l.row ? l.x : term.cols;
        if (x1 > x0) capk_rect(c, x0 * cw, top, (x1 - x0) * cw, ch, px(p->pick));
    }
    for (int x = 0; x < term.cols; x++) {
        if (!(r[x].ch & ~(uint32_t)VT_TAIL) || r[x].ch & VT_TAIL) continue;
        capk_box b = { x * cw, top, r[x].ch & VT_WIDE ? 2 * cw : cw, ch };
        draw_char(a, c, b, &r[x], look_of(p, &r[x]));
    }
    if (term.cur.y != y || term.hidden) return;
    int x = term.cur.x;
    if (x && r[x].ch & VT_TAIL) x--;
    capk_box b = { x * cw, top, r[x].ch & VT_WIDE ? 2 * cw : cw, ch };
    int t = capk_dp(a, 2);
    if (term.shape > 4) rect(c, (capk_box){ b.x, b.y, t, b.h }, p->cursor);
    else if (term.shape > 2) rect(c, (capk_box){ b.x, b.y + b.h - t, b.w, t }, p->cursor);
    else {
        rect(c, b, p->cursor);
        draw_char(a, c, b, &r[x], (look){ p->bg, p->cursor });
    }
}

static void draw_handle(const capk_app *a, capk_canvas *c, const palette *p, struct place at, const char *name)
{
    capk_box v = view_box(a);
    int r = capk_dp(a, 9), x = v.x + at.x * cw, y = row_y(at.row) + ch + r;
    if (y - r < v.y || y - r > v.y + v.h) return;
    capk_circle(c, x, y, r, px(p->cursor));
    capk_access(c, (capk_box){ x - r, y - r, 2 * r, 2 * r }, CAPK_PICTURE, name);
}

static void draw_screen(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box v = view_box(a);
    capk_rect(c, 0, a->safe_top + bar_h(a), c->w, c->h, px(term.reverse ? p->ink : p->bg));
    if (v.x + v.w > c->w || v.y + v.h > c->h) return;
    capk_canvas part = { c->px + v.y * c->stride + v.x, v.w, v.h, c->stride };
    capk_scroll_move(a, &scroll, &y_at, most());
    if (scroll.fling != 0) follow = y_at >= (float)most() - 1;
    else if (follow) y_at = (float)most();
    int skip = (int)y_at / ch, from = skip - history();
    const capk__access_hooks *reader = capk__access;
    capk__access = NULL;                        /* a screen reader is told of whole lines, below, not of each character */
    for (int y = from; y < term.rows; y++) {
        int top = (y - from) * ch - ((int)y_at - skip * ch);
        if (top >= v.h) break;
        draw_row(a, &part, p, y, top);
    }
    capk__access = reader;
    /* a screen reader reads a line that wraps as one; the one with the cursor brings up the keyboard */
    if (reader)
        for (int y = from; y < term.rows; y++) {
            int to = y, here = 0;
            while (to < term.rows - 1 && vt_wraps(&term, to)) to++;
            int top = v.y + (y - from) * ch - ((int)y_at - skip * ch);
            if (top >= v.y + v.h) break;
            here = term.cur.y >= y && term.cur.y <= to;
            char *s = vt_text(&term, 0, y, term.cols, to);
            capk_box b = capk_cross(v, (capk_box){ v.x, top, v.w, (to - y + 1) * ch });
            if (s && b.h && (*s || here)) {
                capk_access(c, b, here ? CAPK_BUTTON : CAPK_TEXT, s);
                if (here) {
                    char what[600];
                    snprintf(what, sizeof what - 20, "%.500s", s);
                    what[capk_utf8_start(what, strlen(what))] = 0;
                    strcat(what, ", type here");
                    capk_access_is(CAPK_LIVE, what);
                }
            }
            free(s);
            y = to;
        }
    capk_scroll_bar(c, a, y_at, most() + v.h, v, px(p->ansi[8]));
    if (picked) {
        draw_handle(a, c, p, first(), "selection start");
        draw_handle(a, c, p, last(), "selection end");
    }
}

static void draw_arrow(capk_canvas *c, capk_box b, int key, uint32_t color)
{
    int s = b.h / 5, cx = b.x + b.w / 2, cy = b.y + b.h / 2;
    for (int k = 0; k <= s; k++) {                      /* from the tip, each line longer */
        int along = k - s / 2;
        if (key == K_UP) capk_rect(c, cx - k, cy + along, 2 * k + 1, 1, color);
        if (key == K_DOWN) capk_rect(c, cx - k, cy - along, 2 * k + 1, 1, color);
        if (key == K_LEFT) capk_rect(c, cx + along, cy - k, 1, 2 * k + 1, color);
        if (key == K_RIGHT) capk_rect(c, cx - along, cy - k, 1, 2 * k + 1, color);
    }
}

static void draw_keys(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box k = keys_box(a);
    capk_rect(c, 0, k.y, c->w, c->h - k.y, px(p->bar));
    for (int i = 0; i < NKEYS; i++) {
        static const char *const said[NKEYS] = { "escape", "slash", "dash", "vertical bar", NULL, NULL, NULL, "page up",
                                                 "tab", "control", "alt", "tilde", NULL, NULL, NULL, "page down" };
        int on = (i == K_CTRL && held & VT_CTRL) || (i == K_ALT && held & VT_ALT);
        int arrow = i == K_UP || i == K_DOWN || i == K_LEFT || i == K_RIGHT;
        uint32_t bg = px(on ? p->key_on : p->key);
        capk_box b = key_box(a, i);
        capk_button_fit(c, a, b, arrow ? 1 : scale(a), bg, arrow ? bg : px(p->key_ink), key_name[i]);
        capk_access_is(i == K_CTRL || i == K_ALT ? on ? CAPK_ON : CAPK_OFF : 0, said[i]);
        if (arrow) draw_arrow(c, b, i, px(p->key_ink));
    }
}

static void draw_bar(capk_app *a, capk_canvas *c, const palette *p)
{
    int h = bar_h(a), size = capk_dp(a, 15);
    capk_rect(c, 0, 0, c->w, a->safe_top + h, px(p->bar));
    if (!h) return;
    uint32_t key = px(p->bar_key), ink = px(p->key_ink);
    capk_theme_button(c, a, theme_box(a), scale(a), key, ink);
    if (picked) {
        static const char *const name[] = { "COPY", "PASTE", "DONE" };
        for (int i = 0; i < 3; i++) capk_button_fit(c, a, bar_button(a, B_COPY + i), scale(a), key, ink, name[i]);
        return;
    }
    capk_button_fit(c, a, bar_button(a, B_LESS), scale(a), key, ink, "A-");
    capk_access_is(0, "smaller text");
    capk_button_fit(c, a, bar_button(a, B_MORE), scale(a), key, ink, "A+");
    capk_access_is(0, "larger text");
    int x = a->safe_left + capk_dp(a, 10), w = bar_button(a, B_LESS).x - capk_dp(a, 8) - x;
    if (w > 0) capk_font_cut(c, others[0], x, a->safe_top + (h - capk_font_line(others[0], size)) / 2, w, size, ink, *term.title ? term.title : "Terminal");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = colors(a);
    term.ink = p->ink;
    term.paper = p->bg;
    fit(a);
    if (!opened) { capk_clear(c, px(p->bg)); return; }
    draw_screen(a, c, p);
    draw_keys(a, c, p);
    draw_bar(a, c, p);
}

/* ------------------------------------------------------------------ touch */

static void set_size(float dp)
{
    dp = dp < LEAST_DP ? LEAST_DP : dp > MOST_DP ? MOST_DP : dp;
    if (dp == kept.dp) return;
    float line = y_at / (float)ch;
    kept.dp = dp;
    measure(app);
    y_at = line * (float)ch;
    capk_redraw(app);
}
static void keep_size(void)
{
    if (capk_save(app, "term.state", &kept, sizeof kept)) LOGE("term: cannot save the size");
    LOGI("term: text of %.1f dp", (double)kept.dp);
}

/* a program with a screen of its own has no history to look back at */
static int wheels(void) { return term.alt || term.mouse; }
static void wheel(int lines, float x, float y)
{
    struct place p = place_at(x, y);
    char s[VT_KEY];
    for (int n = abs(lines); n > 0; n--) {
        int k = term.mouse ? vt_mouse(&term, lines < 0 ? 64 : 65, 1, p.x, (int)(p.row - term.total), s)
                           : vt_key(&term, lines < 0 ? VT_UP : VT_DOWN, 0, s);
        to_shell(s, (size_t)k);
    }
}

static void tapped(float x, float y)
{
    if (picked) { unpick(); return; }
    if (over) { type("", 0); return; }
    if (term.mouse) {
        struct place p = place_at(x, y);
        char s[VT_KEY];
        to_shell(s, (size_t)vt_mouse(&term, 0, 1, p.x, (int)(p.row - term.total), s));
        to_shell(s, (size_t)vt_mouse(&term, 0, 0, p.x, (int)(p.row - term.total), s));
    }
    if (!app->keyboard_up) capk_keyboard(app, 1, &field);
}

static int take_handle(float x, float y)        /* the end of the picked text that the finger is on */
{
    struct place at[2] = { first(), last() };
    float best = (float)capk_dp(app, 26);
    moving = 0;
    for (int i = 0; picked && i < 2; i++) {
        float d = hypotf(x - (float)(view_box(app).x + at[i].x * cw), y - (float)(row_y(at[i].row) + ch + capk_dp(app, 9)));
        if (d < best) { best = d; moving = 1 + i; }
    }
    if (moving) {
        pick[0] = at[0];
        pick[1] = at[1];
        grip = y - (float)(row_y(pick[moving - 1].row) + ch / 2);
    }
    return moving;
}

static int bar_tap(capk_app *a, float x, float y)
{
    if (!bar_h(a) || y > (float)(a->safe_top + bar_h(a))) return 0;
    if (capk_inside(theme_box(a), x, y)) capk_set_theme(a, a->theme + 1);
    else if (picked) {
        if (capk_inside(bar_button(a, B_COPY), x, y)) copy();
        else if (capk_inside(bar_button(a, B_PASTE), x, y)) { unpick(); paste(); }
        else if (capk_inside(bar_button(a, B_DONE), x, y)) unpick();
    } else for (int i = B_LESS; i <= B_MORE; i++)
        if (capk_inside(bar_button(a, i), x, y)) { set_size(kept.dp + (i == B_MORE ? 1 : -1)); keep_size(); }
    capk_redraw(a);
    return 1;
}

static float apart(const AInputEvent *e)
{
    return hypotf(AMotionEvent_getX(e, 0) - AMotionEvent_getX(e, 1), AMotionEvent_getY(e, 0) - AMotionEvent_getY(e, 1));
}

int app_input(capk_app *a, const AInputEvent *e)
{
    static float pinch, pinch_dp;               /* two fingers: how far apart they were at first, and the size then */
    static float turned;                        /* where the wheel's next line counts from */
    static int in_view, dragged;
    if (!opened) return 0;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return hardware_key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int act = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    capk_box v = view_box(a);

    if (act == AMOTION_EVENT_ACTION_SCROLL && wheels()) {
        wheel((int)lroundf(-3 * AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0)), x, y);
        return 1;
    }
    if (act == AMOTION_EVENT_ACTION_DOWN) {
        in_view = 0;
        pinch = 0;
        if (bar_tap(a, x, y)) return 1;
        for (int i = 0; i < NKEYS; i++) if (capk_inside(key_box(a, i), x, y)) { key_down(i); return 1; }
        if (y >= (float)(v.y + v.h)) return 1;
        in_view = 1;
        down_x = x;
        down_y = y;
        turned = y;
        dragged = 0;
        if (take_handle(x, y)) return 1;
        if (scroll.fling == 0) capk_timer_start(&long_press, 450, on_long, NULL);
    }
    if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL) {
        repeating = -1;
        capk_timer_stop(&repeat);
        capk_timer_stop(&long_press);
    }
    if (!in_view && act != AMOTION_EVENT_ACTION_SCROLL) return 1;
    if (act == AMOTION_EVENT_ACTION_POINTER_DOWN && AMotionEvent_getPointerCount(e) == 2) {
        capk_timer_stop(&long_press);
        scroll = (capk_scroll){ 0 };
        moving = 0;
        pinch = apart(e);
        pinch_dp = kept.dp;
        return 1;
    }
    if (pinch > 0) {                            /* the rest of the touch is no scroll */
        if (act == AMOTION_EVENT_ACTION_MOVE && AMotionEvent_getPointerCount(e) >= 2)
            set_size(roundf(pinch_dp * apart(e) / pinch * 2) / 2);
        if (act == AMOTION_EVENT_ACTION_UP) keep_size();
        return 1;
    }
    if (hypotf(x - down_x, y - down_y) > (float)capk_dp(a, 8)) capk_timer_stop(&long_press);
    if (moving) {
        if (act == AMOTION_EVENT_ACTION_MOVE && hypotf(x - down_x, y - down_y) > (float)capk_dp(a, 8)) {
            struct place p = place_at(x + (float)cw / 2, y - grip);
            if (x > (float)(v.x + term.cols * cw - cw / 2)) p.x = term.cols;
            pick[moving - 1] = p;
        }
        if (act == AMOTION_EVENT_ACTION_UP || act == AMOTION_EVENT_ACTION_CANCEL) moving = 0;
        capk_redraw(a);
        return 1;
    }
    if (wheels()) {
        if (act == AMOTION_EVENT_ACTION_MOVE) {
            int n = (int)((turned - y) / (float)ch);
            if (n) wheel(n, x, y);
            turned -= (float)(n * ch);
            if (hypotf(x - down_x, y - down_y) > (float)capk_dp(a, 8)) dragged = 1;
        }
        if (act == AMOTION_EVENT_ACTION_UP && !dragged) tapped(x, y);
        capk_redraw(a);
        return 1;
    }
    int tap = capk_scroll_input(a, &scroll, &y_at, e, v, 3 * ch);
    if (scroll.moved || act == AMOTION_EVENT_ACTION_SCROLL) follow = y_at >= (float)most() - 1;
    if (tap) tapped(x, y);
    return 1;
}

void app_init(capk_app *a)
{
    app = a;
    capk_load_into(a, "term.state", &kept, sizeof kept);
    if (!(kept.dp >= LEAST_DP && kept.dp <= MOST_DP)) kept.dp = 13;
    if (!mono) {
        mono = capk_font_system("monospace");
        for (int i = 1; i < 4; i++) styled[i] = capk_font_system_style("monospace", i & 1, i & 2);
        others[0] = capk_font_system("sans-serif");
        others[1] = capk_font_file("/system/fonts/NotoSansSymbols-Regular-Subsetted.ttf", 0);
    }
}
