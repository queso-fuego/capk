/* term: a terminal, with Android's own shell in it. vt.c makes a grid of cells of what the shell writes,
 * shell.c runs it, glyphs.c draws lines and blocks.
 * A tap brings the keyboard up; under the text are the keys that it lacks, where CTRL and ALT go with the
 * next key. A drag looks back, or in a program with a screen of its own is the arrow keys, or the wheel; two
 * fingers, or A- and A+, change the size. A long press picks a word, and then its ends can be moved.
 * + starts another shell, and with more than one a row of tabs shows them. A program runs on
 * when the app is left, with a notification; shells that only wait are left to Android. */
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

/* Several shells at once, each with a terminal; one is on the screen, and the others go on. */
typedef struct {
    vt term;
    shell *sh;                                  /* NULL: it has ended */
    int over;                                   /* so it has: a key starts another */
    float y_at;                                 /* how far down the list of all rows the view is, in pixels */
    int follow;                                 /* it is at the end, and stays there */
    int64_t y_from;                             /* the number of the list's first row */
    unsigned rung;                              /* the bells heard */
    char name[128];                             /* what its tab says */
    int news;                                   /* it wrote something since it was last on the screen */
} tab;
#define MOST_TABS 8
static tab *tabs[MOST_TABS], *front;
static int ntabs;

static struct saved { float dp; } kept = { 13 };        /* term.state: the size of the text */
#define LEAST_DP 6
#define MOST_DP 32

static capk_font *mono, *styled[4], *others[2];        /* styled: 1 bold, 2 italic */
static int cw, ch;                              /* a cell */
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
    uint32_t ink = front->term.reverse ? p->bg : p->ink, paper = front->term.reverse ? p->ink : p->bg;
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
enum { B_NEW, B_LESS, B_MORE, B_COPY, B_PASTE, B_DONE };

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
/* +, A- and A+, or while text is picked COPY, PASTE and DONE */
static capk_box bar_button(const capk_app *a, int i)
{
    int h = bar_h(a) - 2 * capk_dp(a, 6), gap = capk_dp(a, 6), y = a->safe_top + capk_dp(a, 6);
    if (i >= B_COPY) {
        int w = capk_dp(a, 64);
        return (capk_box){ a->safe_left + gap + (i - B_COPY) * (w + gap), y, w, h };
    }
    int w = capk_dp(a, 40), right = theme_box(a).x - gap;
    return (capk_box){ right - (3 - i) * w - (2 - i) * gap, y, w, h };
}
/* the tabs, below the bar; not where the keyboard leaves little room */
static int strip_h(const capk_app *a)
{
    return ntabs > 1 && capk_bottom(a) - a->safe_top >= capk_dp(a, 300) ? capk_dp(a, 36) : 0;
}
static int place_of(const tab *t) { int i = 0; while (i < ntabs && tabs[i] != t) i++; return i; }
static capk_box tab_box(const capk_app *a, int i)       /* the one on the screen is wider, if they are narrow */
{
    capk_box s = capk_safe(a);
    int at = place_of(front), wide = s.w / ntabs > capk_dp(a, 110) ? s.w / ntabs : capk_dp(a, 110);
    int w = ntabs > 1 ? (s.w - wide) / (ntabs - 1) : 0;
    return (capk_box){ s.x + i * w + (i > at ? wide - w : 0), a->safe_top + bar_h(a), i == at ? wide : w, strip_h(a) };
}
static capk_box close_box(const capk_app *a)            /* at the right end of that one */
{
    capk_box b = tab_box(a, place_of(front));
    int w = capk_dp(a, 36);
    return (capk_box){ b.x + b.w - w, b.y, w, b.h };
}
static capk_box view_box(const capk_app *a)
{
    int y = a->safe_top + bar_h(a) + strip_h(a), pad = capk_dp(a, 4);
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

static int past(const tab *t) { return t->term.page[t->term.alt].hist; }        /* rows above the screen */

/* the rows that there are, history and screen, are a list; how far down it the view can be */
static int history(void) { return past(front); }
static int most(void)
{
    int below = front->term.rows * ch - view_box(app).h;
    return history() * ch + (below > 0 ? below : 0);
}
static int row_y(int64_t number)                /* where a row of that number is on the screen */
{
    return view_box(app).y + (int)((number - front->term.total + history()) * ch) - (int)front->y_at;
}

static void to_shell(const char *s, size_t n) { if (n && front->sh) shell_write(front->sh, s, n); }
static void answered(void *user, const char *s, size_t n)
{
    tab *t = user;
    if (t->sh) shell_write(t->sh, s, n);
}

/* what the tabs say changes with what runs, a little after something is written */
static capk_timer naming;
static void name_tabs(void);
static void on_names(void *data) { (void)data; name_tabs(); capk_redraw(app); }

static void on_out(void *user, const char *s, size_t n)
{
    tab *t = user;
    vt_put(&t->term, s, n);
    /* looking at what was before, the user goes on seeing it, for as long as it is there */
    int64_t from = t->term.total - past(t);
    if (!t->follow) t->y_at -= (float)(from - t->y_from) * (float)ch;
    t->y_from = from;
    if (t->term.bells != t->rung) { t->rung = t->term.bells; capk_vibrate(app, 25); }
    if (ntabs > 1 && !naming.on) capk_timer_start(&naming, 300, on_names, NULL);
    if (t == front) capk_redraw(app);
    else t->news = 1;
}

static void say_in(tab *t, const char *s) { on_out(t, s, strlen(s)); }
static void say(const char *s) { say_in(front, s); }

static void close_tab(tab *t);
static void on_ended(void *user, int status)
{
    tab *t = user;
    char s[120];
    LOGI("term: the shell has ended, %d", status);
    t->sh = NULL;
    t->over = 1;
    if (ntabs > 1) { close_tab(t); return; }
    snprintf(s, sizeof s, "\033[?1049l\033[?1000l\033[?25l\033[0m\r\n[The shell has ended (%d). A key starts another.]\r\n", status);
    say_in(t, s);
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

static void start_shell(tab *t, const char *dir)        /* dir NULL: at home */
{
    char s[200];
    first_shrc();
    t->over = 0;
    vt_reset(&t->term);
    t->sh = shell_start(app->activity->internalDataPath, dir, t->term.cols, t->term.rows, on_out, on_ended, t);
    if (t->sh) return;
    t->over = 1;
    snprintf(s, sizeof s, "[No shell: %s. A key tries again.]\r\n", strerror(errno));
    say_in(t, s);
}

/* Every key and paste comes by here: it shows the screen's end, and gives an ended shell a successor */
static void type(const char *s, size_t n)
{
    if (front->over) {
        say("\033[2J\033[H");
        start_shell(front, NULL);
        return;
    }
    capk_scroll_stop(app, &scroll);
    front->follow = 1;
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
    if (want_cols != front->term.cols) unpick();        /* its rows are others now */
    for (int i = 0; i < ntabs; i++) {
        tab *t = tabs[i];
        if (vt_resize(&t->term, want_cols, want_rows)) { LOGE("term: no memory for %d x %d", want_cols, want_rows); continue; }
        if (t->sh) shell_size(t->sh, t->term.cols, t->term.rows);
        t->y_from = t->term.total - past(t);
    }
    LOGI("term: %d x %d", front->term.cols, front->term.rows);
    capk_redraw(app);
}

static void room_for(const capk_app *a, int *cols, int *rows)
{
    capk_box v = view_box(a);
    measure(a);
    *cols = v.w / cw;
    *rows = v.h / ch;
    *cols = *cols < 2 ? 2 : *cols > VT_MAX_COLS ? VT_MAX_COLS : *cols;
    *rows = *rows < 1 ? 1 : *rows > VT_MAX_ROWS ? VT_MAX_ROWS : *rows;
}

static void show_tab(tab *t);
static void add_tab(capk_app *a)                /* one more, in the folder of the one on the screen */
{
    char dir[1024];
    if (ntabs == MOST_TABS) { capk_toast(a, "There is no room for more shells"); return; }
    int has = front && front->sh && !shell_dir(front->sh, dir, sizeof dir), cols, rows;
    tab *t = calloc(1, sizeof *t);
    if (!t) return;
    tabs[ntabs++] = t;
    room_for(a, &cols, &rows);
    t->follow = 1;
    t->term.send = answered;
    t->term.user = t;
    if (vt_open(&t->term, cols, rows)) { ntabs--; free(t); capk_toast(a, "There is no memory for another shell"); return; }
    want_cols = cols;
    want_rows = rows;
    if (ntabs > 1) capk_timer_start(&resting, 80, on_rest, NULL);       /* the tabs took some rows from the others */
    show_tab(t);
    start_shell(t, has ? dir : NULL);
    name_tabs();
}

static void fit(capk_app *a)
{
    int cols, rows;
    if (!ntabs) add_tab(a);
    if (!ntabs) return;
    room_for(a, &cols, &rows);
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
    type(s, (size_t)vt_key(&front->term, key, mods | held, s));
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
    if (!held && !front->over && !strchr(s, '\n')) type(s, strlen(s));
    else while (*s) { unsigned cp = capk_utf8_next(&s); press_char(cp, 0); }
    *nothing = 0;
    field.cur = field.sel = 0;
}

static void paste(void)
{
    char *s = capk_clipboard_get(app);
    size_t n = 0;
    char *p = s && *s ? vt_paste(&front->term, s, &n) : NULL;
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

/* ------------------------------------------------------------------ tabs */

static tab *sure;                               /* its cross was pressed once while a program ran */

static void show_tab(tab *t)
{
    if (t != front) {
        unpick();
        capk_scroll_stop(app, &scroll);
        held = 0;
        repeating = -1;
    }
    front = t;
    front->news = 0;
    sure = NULL;
    capk_redraw(app);
}
static void next_tab(int by) { show_tab(tabs[(place_of(front) + by + ntabs) % ntabs]); }

static void close_tab(tab *t)                   /* not the only one */
{
    int i = place_of(t);
    if (t->sh) shell_stop(t->sh);
    memmove(tabs + i, tabs + i + 1, (size_t)(--ntabs - i) * sizeof *tabs);
    if (t == front) show_tab(tabs[i < ntabs ? i : ntabs - 1]);
    if (t == sure) sure = NULL;
    vt_free(&t->term);
    free(t);
    LOGI("term: %d shells", ntabs);
    capk_redraw(app);
}

static void press_close(void)
{
    char name[64], text[120];
    if (ntabs < 2) return;
    if (front->sh && sure != front && shell_busy(front->sh)) {
        if (!shell_name(front->sh, name, sizeof name)) strcpy(name, "A program");
        sure = front;
        snprintf(text, sizeof text, "%s is running: press again to end it", name);
        capk_toast(app, text);
        return;
    }
    close_tab(front);
}

/* what a tab says: the program in it, by the title it gave itself if it did, or the shell's folder */
static void tab_name(const tab *t, char *s, size_t n)
{
    if (!t->sh) snprintf(s, n, "ended");
    else if (shell_name(t->sh, s, n) && *t->term.title) snprintf(s, n, "%s", t->term.title);
}
static void name_tabs(void) { for (int i = 0; ntabs > 1 && i < ntabs; i++) tab_name(tabs[i], tabs[i]->name, sizeof tabs[i]->name); }

/* ------------------------------------------------------------------ in the background */

/* When the app is left while programs run, a notification keeps it going until they have ended. A shell that
   only waits is left to Android, which freezes the app. */
static capk_timer looking;
static int away, staying, asked_once;
static char stay_title[100];

static const capk_canvas *notice_icon(void)             /* a prompt */
{
    static uint32_t dots[48 * 48];
    static capk_canvas c = { dots, 48, 48, 48 };
    uint32_t on = RGB(255, 255, 255);
    capk_line(&c, 9, 12, 21, 24, 5, on);
    capk_line(&c, 21, 24, 9, 36, 5, on);
    capk_rect(&c, 24, 34, 16, 5, on);
    return &c;
}

static void keep_on(void *data)
{
    char title[sizeof stay_title] = "", name[64];
    int busy = 0, awake = 0;
    (void)data;
    for (int i = 0; away && i < ntabs; i++) {
        if (!tabs[i]->sh || !shell_busy(tabs[i]->sh)) continue;
        if (!shell_name(tabs[i]->sh, name, sizeof name)) strcpy(name, "A program");
        busy++;
        awake |= !tabs[i]->term.alt;                    /* vi and the like wait for the user, who is not there */
    }
    if (busy == 1) snprintf(title, sizeof title, "%s is running", name);
    else if (busy) snprintf(title, sizeof title, "Programs run in %d shells", busy);
    static int was_awake;
    if (busy && (!staying || awake != was_awake || strcmp(title, stay_title))) {
        capk_notice n = { .title = title, .icon = notice_icon() };
        if (!capk_background(app, &n, awake)) staying = 1;
        strcpy(stay_title, title);
        was_awake = awake;
    } else if (!busy && staying) {
        capk_background(app, NULL, 0);
        staying = 0;
    }
    if (staying) capk_timer_start(&looking, 2000, keep_on, NULL);
    else capk_timer_stop(&looking);
}

static void on_life(int resumed)
{
    int stayed = staying;
    away = !resumed;
    keep_on(NULL);
    if (resumed && stayed && !asked_once) {             /* else the notification does not show */
        asked_once = 1;
        capk_permission(app, "android.permission.POST_NOTIFICATIONS", 1);
    }
}

static int tab_key(int code, int meta, int down)        /* ctrl tab, ctrl shift tab; ctrl shift T and W */
{
    int shift = meta & AMETA_SHIFT_ON;
    if (!(meta & AMETA_CTRL_ON) || !(code == AKEYCODE_TAB || (shift && (code == AKEYCODE_T || code == AKEYCODE_W)))) return 0;
    if (!down) return 1;
    if (code == AKEYCODE_TAB) next_tab(shift ? -1 : 1);
    else if (code == AKEYCODE_T) add_tab(app);
    else press_close();
    return 1;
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
    if (tab_key(code, meta, AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN)) return 1;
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
    if (key && mods == VT_SHIFT && (key == VT_PGUP || key == VT_PGDN) && !front->term.alt) {
        front->y_at += (float)((key == VT_PGUP ? -1 : 1) * view_box(a).h);
        front->follow = front->y_at >= (float)most() - 1;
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
    int64_t from = front->term.total - history();
    struct place p = { from + (int64_t)floorf((y - (float)v.y + (float)(int)front->y_at) / (float)ch), (int)floorf((x - (float)v.x) / (float)cw) };
    if (p.row < from) p.row = from;
    if (p.row >= front->term.total + front->term.rows) p.row = front->term.total + front->term.rows - 1;
    if (p.x < 0) p.x = 0;
    if (p.x >= front->term.cols) p.x = front->term.cols - 1;
    return p;
}

static float down_x, down_y;
static capk_timer long_press;
static void on_long(void *data)
{
    (void)data;
    struct place p = place_at(down_x, down_y);
    int x0 = p.x, y0 = (int)(p.row - front->term.total), x1, y1;
    vt_word(&front->term, &x0, &y0, &x1, &y1);
    pick[0] = (struct place){ front->term.total + y0, x0 };
    pick[1] = (struct place){ front->term.total + y1, x1 };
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
    char *s = vt_text(&front->term, f.x, (int)(f.row - front->term.total), l.x, (int)(l.row - front->term.total));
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
            if (cp > 126 && !capk_font_has(f, cp)) {    /* from another font, in the middle, and no wider than it may be */
                int i = 0, own = size;
                while (i < 2 && !capk_font_has(others[i], cp)) i++;
                if (i < 2) f = others[i];               /* else it is an emoji, or no font has it */
                int w = capk_font_width(f, size, s);
                if (w > b.w) { size = size * b.w / w; w = b.w; }
                y += capk_font_ascent(mono, own) - capk_font_ascent(f, size);
                x += (b.w - w) / 2;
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
    const vt_cell *r = vt_row(&front->term, y);
    int64_t number = front->term.total + y;
    struct place f = first(), l = last();
    uint32_t base = front->term.reverse ? p->ink : p->bg;
    for (int x = 0, n; x < front->term.cols; x += n) {         /* first what is behind, in runs */
        uint32_t paper = look_of(p, &r[x]).paper;
        for (n = 1; x + n < front->term.cols && look_of(p, &r[x + n]).paper == paper; n++) {}
        if (paper != base) capk_rect(c, x * cw, top, n * cw, ch, px(paper));
    }
    if (picked && number >= f.row && number <= l.row) {
        int x0 = number == f.row ? f.x : 0, x1 = number == l.row ? l.x : front->term.cols;
        if (x1 > x0) capk_rect(c, x0 * cw, top, (x1 - x0) * cw, ch, px(p->pick));
    }
    for (int x = 0; x < front->term.cols; x++) {
        if (!(r[x].ch & ~(uint32_t)VT_TAIL) || r[x].ch & VT_TAIL) continue;
        capk_box b = { x * cw, top, r[x].ch & VT_WIDE ? 2 * cw : cw, ch };
        draw_char(a, c, b, &r[x], look_of(p, &r[x]));
    }
    if (front->term.cur.y != y || front->term.hidden) return;
    int x = front->term.cur.x;
    if (x && r[x].ch & VT_TAIL) x--;
    capk_box b = { x * cw, top, r[x].ch & VT_WIDE ? 2 * cw : cw, ch };
    int t = capk_dp(a, 2);
    if (front->term.shape > 4) rect(c, (capk_box){ b.x, b.y, t, b.h }, p->cursor);
    else if (front->term.shape > 2) rect(c, (capk_box){ b.x, b.y + b.h - t, b.w, t }, p->cursor);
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
    capk_rect(c, 0, a->safe_top + bar_h(a) + strip_h(a), c->w, c->h, px(front->term.reverse ? p->ink : p->bg));
    if (v.x + v.w > c->w || v.y + v.h > c->h) return;
    capk_canvas part = { c->px + v.y * c->stride + v.x, v.w, v.h, c->stride };
    capk_scroll_move(a, &scroll, &front->y_at, most());
    if (scroll.fling != 0) front->follow = front->y_at >= (float)most() - 1;
    else if (front->follow) front->y_at = (float)most();
    int skip = (int)front->y_at / ch, from = skip - history();
    const capk__access_hooks *reader = capk__access;
    capk__access = NULL;                        /* a screen reader is told of whole lines, below, not of each character */
    for (int y = from; y < front->term.rows; y++) {
        int top = (y - from) * ch - ((int)front->y_at - skip * ch);
        if (top >= v.h) break;
        draw_row(a, &part, p, y, top);
    }
    capk__access = reader;
    /* a screen reader reads a line that wraps as one; the one with the cursor brings up the keyboard */
    if (reader)
        for (int y = from; y < front->term.rows; y++) {
            int to = y, here = 0;
            while (to < front->term.rows - 1 && vt_wraps(&front->term, to)) to++;
            int top = v.y + (y - from) * ch - ((int)front->y_at - skip * ch);
            if (top >= v.y + v.h) break;
            here = front->term.cur.y >= y && front->term.cur.y <= to;
            char *s = vt_text(&front->term, 0, y, front->term.cols, to);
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
    capk_scroll_bar(c, a, front->y_at, most() + v.h, v, px(p->ansi[8]));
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
    capk_button_fit(c, a, bar_button(a, B_NEW), scale(a), key, ink, "+");
    capk_access_is(0, "another shell");
    capk_button_fit(c, a, bar_button(a, B_LESS), scale(a), key, ink, "A-");
    capk_access_is(0, "smaller text");
    capk_button_fit(c, a, bar_button(a, B_MORE), scale(a), key, ink, "A+");
    capk_access_is(0, "larger text");
    int x = a->safe_left + capk_dp(a, 10), w = bar_button(a, B_NEW).x - capk_dp(a, 8) - x;
    if (w > 0) capk_font_cut(c, others[0], x, a->safe_top + (h - capk_font_line(others[0], size)) / 2, w, size, ink, *front->term.title ? front->term.title : "Terminal");
}

static void draw_strip(capk_app *a, capk_canvas *c, const palette *p)
{
    int h = strip_h(a), size = capk_dp(a, 13), pad = capk_dp(a, 8), t = capk_dp(a, 2);
    if (!h) return;
    capk_rect(c, 0, a->safe_top + bar_h(a), c->w, h, px(p->bar));
    for (int i = 0; i < ntabs; i++) {
        capk_box b = tab_box(a, i), x = close_box(a);
        int on = tabs[i] == front, y = b.y + (h - capk_font_line(others[0], size)) / 2;
        uint32_t bg = px(on ? front->term.reverse ? p->ink : p->bg : p->bar), ink = px(on && front->term.reverse ? p->bg : p->key_ink);
        char text[160], label[16];
        const char *name = tabs[i]->name;
        snprintf(label, sizeof label, "SHELL %d", i + 1);
        snprintf(text, sizeof text, "Shell %d, %s%s", i + 1, name, tabs[i]->news ? ", with news" : "");
        if (on) b.w -= x.w;
        capk_button(c, b, 1, bg, bg, label);
        capk_access_is(on ? CAPK_CHOSEN : 0, text);
        if (b.w < capk_dp(a, 64)) snprintf(text, sizeof text, "%d", i + 1);      /* else a letter or two of it */
        else snprintf(text, sizeof text, "%d %s", i + 1, name);
        capk_font_cut(c, others[0], b.x + pad, y, b.w - pad - (on ? 0 : pad / 2), size, ink, text);
        if (tabs[i]->news) capk_circle(c, b.x + b.w - pad, b.y + pad, capk_dp(a, 3), px(p->cursor));
        if (!on) { capk_rect(c, b.x + b.w - 1, b.y + pad, 1, h - 2 * pad, px(p->bar_key)); continue; }
        capk_button(c, x, 1, bg, bg, "CLOSE SHELL");
        capk_access_is(0, "end this shell");
        int cx = x.x + x.w / 2, cy = x.y + h / 2, r = capk_dp(a, 4);
        uint32_t cross = sure == front ? px(p->ansi[1]) : ink;
        capk_line(c, cx - r, cy - r, cx + r, cy + r, t, cross);
        capk_line(c, cx - r, cy + r, cx + r, cy - r, t, cross);
    }
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = colors(a);
    for (int i = 0; i < ntabs; i++) { tabs[i]->term.ink = p->ink; tabs[i]->term.paper = p->bg; }
    fit(a);
    if (!ntabs) { capk_clear(c, px(p->bg)); return; }
    draw_screen(a, c, p);
    draw_keys(a, c, p);
    draw_bar(a, c, p);
    draw_strip(a, c, p);
}

/* ------------------------------------------------------------------ touch */

static void set_size(float dp)
{
    dp = dp < LEAST_DP ? LEAST_DP : dp > MOST_DP ? MOST_DP : dp;
    if (dp == kept.dp) return;
    float line = front->y_at / (float)ch;
    kept.dp = dp;
    measure(app);
    front->y_at = line * (float)ch;
    capk_redraw(app);
}
static void keep_size(void)
{
    if (capk_save(app, "term.state", &kept, sizeof kept)) LOGE("term: cannot save the size");
    LOGI("term: text of %.1f dp", (double)kept.dp);
}

/* a program with a screen of its own has no history to look back at */
static int wheels(void) { return front->term.alt || front->term.mouse; }
static void wheel(int lines, float x, float y)
{
    struct place p = place_at(x, y);
    char s[VT_KEY];
    for (int n = abs(lines); n > 0; n--) {
        int k = front->term.mouse ? vt_mouse(&front->term, lines < 0 ? 64 : 65, 1, p.x, (int)(p.row - front->term.total), s)
                           : vt_key(&front->term, lines < 0 ? VT_UP : VT_DOWN, 0, s);
        to_shell(s, (size_t)k);
    }
}

static void tapped(float x, float y)
{
    if (picked) { unpick(); return; }
    if (front->over) { type("", 0); return; }
    if (front->term.mouse) {
        struct place p = place_at(x, y);
        char s[VT_KEY];
        to_shell(s, (size_t)vt_mouse(&front->term, 0, 1, p.x, (int)(p.row - front->term.total), s));
        to_shell(s, (size_t)vt_mouse(&front->term, 0, 0, p.x, (int)(p.row - front->term.total), s));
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
    int bar = a->safe_top + bar_h(a);
    if (strip_h(a) && y > (float)bar && y <= (float)(bar + strip_h(a))) {
        if (capk_inside(close_box(a), x, y)) press_close();
        else for (int i = 0; i < ntabs; i++) if (capk_inside(tab_box(a, i), x, y)) { show_tab(tabs[i]); break; }
        capk_redraw(a);
        return 1;
    }
    if (!bar_h(a) || y > (float)bar) return 0;
    if (capk_inside(theme_box(a), x, y)) capk_set_theme(a, a->theme + 1);
    else if (picked) {
        if (capk_inside(bar_button(a, B_COPY), x, y)) copy();
        else if (capk_inside(bar_button(a, B_PASTE), x, y)) { unpick(); paste(); }
        else if (capk_inside(bar_button(a, B_DONE), x, y)) unpick();
    } else if (capk_inside(bar_button(a, B_NEW), x, y)) add_tab(a);
    else for (int i = B_LESS; i <= B_MORE; i++)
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
    if (!ntabs) return 0;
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
            if (x > (float)(v.x + front->term.cols * cw - cw / 2)) p.x = front->term.cols;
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
    int tap = capk_scroll_input(a, &scroll, &front->y_at, e, v, 3 * ch);
    if (scroll.moved || act == AMOTION_EVENT_ACTION_SCROLL) front->follow = front->y_at >= (float)most() - 1;
    if (tap) tapped(x, y);
    return 1;
}

void app_init(capk_app *a)
{
    app = a;
    capk_load_into(a, "term.state", &kept, sizeof kept);
    if (!(kept.dp >= LEAST_DP && kept.dp <= MOST_DP)) kept.dp = 13;
    capk_on_lifecycle(on_life);
    if (!mono) {
        mono = capk_font_system("monospace");
        for (int i = 1; i < 4; i++) styled[i] = capk_font_system_style("monospace", i & 1, i & 2);
        others[0] = capk_font_system("sans-serif");
        others[1] = capk_font_file("/system/fonts/NotoSansSymbols-Regular-Subsetted.ttf", 0);
    }
}
