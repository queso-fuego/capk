/* runtime/edit.c on the host, under ASan and UBSan: taps, long presses, the handles, the menu,
 * keys and what the on-screen keyboard makes of the text, with Android faked. The text is in
 * the 5x7 font at scale 2: each character is 12 pixels wide, each row 20 high. */
#define TEST "edit"
#include "check.h"
#include "capk.h"
#include <android/font_matcher.h>
#include <stdarg.h>
#include <string.h>

struct AInputEvent { int type, action, key, meta; float x, y; };
int32_t AInputEvent_getType(const AInputEvent *e) { return e->type; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { return e->action; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)i; return e->x; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)i; return e->y; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *e) { return e->key; }
int32_t AKeyEvent_getAction(const AInputEvent *e) { return e->action; }
int32_t AKeyEvent_getMetaState(const AInputEvent *e) { return e->meta; }

int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
AFontMatcher *AFontMatcher_create(void) { return NULL; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)m; (void)w; (void)i; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *f, const uint16_t *t, const uint32_t n, uint32_t *r)
{
    (void)m; (void)f; (void)t; (void)n; (void)r;
    return NULL;
}
uint16_t AFont_getWeight(const AFont *f) { (void)f; return 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { (void)f; return ""; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

static char clip[256], toast[64];
static int clip_fails;
void capk_redraw(capk_app *a) { (void)a; }
void capk_toast(capk_app *a, const char *s) { (void)a; snprintf(toast, sizeof toast, "%s", s); }
void capk_keyboard(capk_app *a, int show, capk_edit *e) { (void)e; a->keyboard_up = show; }
int capk_clipboard_set(capk_app *a, const char *s) { (void)a; if (!clip_fails) snprintf(clip, sizeof clip, "%s", s); return -clip_fails; }
char *capk_clipboard_get(capk_app *a) { (void)a; return *clip ? strdup(clip) : NULL; }
int capk_key_char(capk_app *a, const AInputEvent *e)
{
    (void)a;
    return e->key >= AKEYCODE_A && e->key <= AKEYCODE_Z && !(e->meta & AMETA_CTRL_ON) ? e->key - AKEYCODE_A + 'a' : 0;
}
static capk_call *due;                  /* the one timer, which goes off when the test says */
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)data; due = fn; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; due = NULL; }
static void ring(void) { capk_call *fn = due; due = NULL; if (fn) fn(NULL); }

/* ------------------------------------------------------------------ */

#define CW 12
#define LH 20
static capk_app app;
static uint32_t px[600 * 800];
static capk_canvas screen = { px, 600, 800, 600 };
static capk_box box = { 60, 200, 242, 200 };           /* 20 characters and the cursor, 10 rows */
static capk_box where(capk_app *a) { (void)a; return box; }
static int changes, entered;
static void on_change(capk_app *a) { (void)a; changes++; }
static void on_enter(capk_app *a) { (void)a; entered++; }
static char text[200];
static capk_edit ed;

static void frame(void)
{
    capk__ui_frame();
    capk_clear(&screen, RGB(0, 0, 0));
    capk_edit_draw(&app, &screen, &ed, RGB(255, 255, 255), RGB(0, 200, 0), 1);
    capk_edit_over(&app, &screen, &ed, RGB(0, 200, 0));
}
static void begin(const char *s, void (*enter)(capk_app *))
{
    snprintf(text, sizeof text, "%s", s);
    free(ed.rows);
    ed = (capk_edit){ .text = text, .size = sizeof text, .px = 18, .box = where, .changed = on_change, .enter = enter };
    changes = entered = app.keyboard_up = 0;
    *toast = 0;
    due = NULL;
    frame();
}
static int event(int action, float x, float y)
{
    AInputEvent e = { AINPUT_EVENT_TYPE_MOTION, action, 0, 0, x, y };
    int r = capk_edit_input(&app, &ed, &e);
    frame();
    return r;
}
static int down(float x, float y) { return event(AMOTION_EVENT_ACTION_DOWN, x, y); }
static int move(float x, float y) { return event(AMOTION_EVENT_ACTION_MOVE, x, y); }
static int up(float x, float y) { return event(AMOTION_EVENT_ACTION_UP, x, y); }
static int key(int code, int meta)
{
    AInputEvent e = { AINPUT_EVENT_TYPE_KEY, AKEY_EVENT_ACTION_DOWN, code, meta, 0, 0 };
    int r = capk_edit_input(&app, &ed, &e);
    e.action = AKEY_EVENT_ACTION_UP;
    capk_edit_input(&app, &ed, &e);
    frame();
    return r;
}
/* just right of the middle of column col of row r: the cursor goes after it */
static float cx(int col) { return (float)(box.x + col * CW) + CW / 2.0f + 1; }
static float cy(int r) { return (float)(box.y + r * LH) + LH / 2.0f; }
static void long_press(int col, int r) { down(cx(col), cy(r)); ring(); frame(); up(cx(col), cy(r)); }
static int find(const char *label, capk_box *b)
{
    const char *s;
    for (int i = 0; capk__ui_drawn(i, b, &s); i++) if (!strcmp(s, label)) return 1;
    return 0;
}
static int shown(const char *label) { capk_box b; return find(label, &b); }
static int press(const char *label)
{
    capk_box b;
    if (!find(label, &b)) return 0;
    down((float)(b.x + b.w / 2), (float)(b.y + b.h / 2));
    up((float)(b.x + b.w / 2), (float)(b.y + b.h / 2));
    return 1;
}
static int is(int sel, int cur) { return ed.sel == sel && ed.cur == cur; }
#define STATE "\"%s\" %d %d", text, ed.sel, ed.cur

static void drag_handle(const char *label, int col, int r)     /* to the left edge of column col */
{
    capk_box b, at = capk_edit_place(&ed, !strcmp(label, "SELECTION END") ? (ed.cur > ed.sel ? ed.cur : ed.sel)
                                                                        : (ed.cur < ed.sel ? ed.cur : ed.sel));
    if (!find(label, &b)) { CHECK(0, "no %s", label); return; }
    float x = (float)(b.x + b.w / 2), y = (float)(b.y + b.h / 2);
    float tx = x + (float)(box.x + col * CW - at.x), ty = y + (float)(box.y + r * LH - at.y);
    CHECK(down(x, y), "a handle is not held");
    move((x + tx) / 2, (y + ty) / 2);
    move(tx, ty);
    up(tx, ty);
}

static void test_touch(void)
{
    begin("hello brave new world, it's me\nsecond line\n\nlast", NULL);        /* wraps after "new " */
    CHECK(ed.nrows == 5 && ed.rows[0].to == 16 && ed.rows[1].from == 16, "%d rows, the first to %d", ed.nrows, ed.rows[0].to);
    CHECK(down(cx(8), cy(0)) && up(cx(8), cy(0)) && is(9, 9) && app.keyboard_up, "a tap: " STATE);
    down(cx(2), cy(1)); up(cx(2), cy(1));
    CHECK(is(19, 19), "a tap in a wrapped row: " STATE);
    down(cx(19), cy(0)); up(cx(19), cy(0));
    CHECK(is(15, 15), "a tap past a wrapped row stays in it: " STATE);
    down(cx(3), cy(9)); up(cx(3), cy(9));
    CHECK(is((int)strlen(text), (int)strlen(text)), "a tap below it all is at the end: " STATE);

    down(cx(8), cy(0));
    CHECK(is(ed.cur, ed.cur) && due, "a press is not waited for");
    ring(); frame();
    CHECK(is(6, 11) && shown("SELECTION START") && shown("SELECTION END") && !shown("MENU CUT"), "a long press: " STATE);
    move(cx(13), cy(0));
    CHECK(is(6, 15), "on to the next word: " STATE);
    move(cx(1), cy(0));
    CHECK(is(11, 0), "and back over the first: " STATE);
    move(cx(8), cy(0)); up(cx(8), cy(0));
    CHECK(is(6, 11) && shown("MENU CUT") && shown("MENU COPY") && shown("MENU PASTE") && shown("MENU ALL"), "no menu: " STATE);

    drag_handle("SELECTION END", 5, 1);
    CHECK(is(6, 21) && shown("MENU COPY"), "the end to the next row: " STATE);
    drag_handle("SELECTION START", 2, 0);
    CHECK(is(21, 2), "the start to the left: " STATE);
    drag_handle("SELECTION START", 4, 2);
    CHECK(is(21, 35), "the start past the end: " STATE);
    drag_handle("SELECTION END", 5, 1);
    CHECK(ed.cur != ed.sel, "dragged down to nothing: " STATE);

    long_press(8, 1);                                      /* "it's" */
    CHECK(is(23, 27), "a word with an apostrophe: " STATE);
    long_press(4, 1);
    CHECK(is(16, 21), "a word that ends in a comma: " STATE);
    long_press(3, 3);
    CHECK(is(43, 43) && shown("MENU PASTE") && shown("MENU ALL") && !shown("MENU CUT"), "on an empty line: " STATE);
    CHECK(press("MENU ALL") && is(0, (int)strlen(text)) && shown("MENU CUT") && !shown("MENU ALL"), "ALL: " STATE);
    CHECK(down(cx(1), cy(0)) && !move(cx(1), cy(0) + 400) == 0 && !due && is(0, (int)strlen(text)), "a drag changes it: " STATE);
    up(cx(1), cy(0) + 400);
    down(cx(1), cy(0)); up(cx(1), cy(0));
    CHECK(is(2, 2) && !shown("MENU CUT") && !shown("SELECTION END"), "a tap lets go of it: " STATE);
    CHECK(!down(10, 10) && !up(10, 10), "a touch outside is taken");
    CHECK(changes == 0, "%d changes", changes);
}

static void test_menu(void)
{
    begin("one two three", NULL);
    long_press(5, 0);
    CHECK(press("MENU COPY") && !strcmp(clip, "two") && is(7, 7) && !shown("MENU COPY"), STATE);
    long_press(0, 0);
    CHECK(press("MENU PASTE") && !strcmp(text, "two two three") && is(3, 3), "PASTE: " STATE);
    long_press(9, 0);
    CHECK(press("MENU CUT") && !strcmp(clip, "three") && !strcmp(text, "two two ") && is(8, 8), STATE);
    CHECK(changes == 2, "%d changes", changes);
    clip_fails = 1;
    long_press(0, 0);
    CHECK(press("MENU CUT") && !strcmp(text, "two two ") && *toast, "a CUT that cannot copy: " STATE);
    clip_fails = 0;
    memset(clip, 'x', 250); clip[250] = 0; *toast = 0;
    long_press(0, 0);
    CHECK(press("MENU PASTE") && !strcmp(text, "two two ") && *toast, "a PASTE that does not fit: " STATE);
    *clip = *toast = 0;
    long_press(0, 0);
    CHECK(press("MENU PASTE") && !strcmp(text, "two two ") && *toast, "nothing to PASTE: " STATE);

    begin("", NULL);
    strcpy(clip, "a\r\nb");
    long_press(0, 0);
    CHECK(!shown("MENU ALL") && press("MENU PASTE") && !strcmp(text, "a\nb") && is(3, 3), "into no text: " STATE);
    begin("x", on_enter);
    ed.cur = ed.sel = 1;
    strcpy(clip, "a\nb");
    capk_edit_do(&app, &ed, CAPK_PASTE);
    CHECK(!strcmp(text, "xa b") && !entered, "lines into a single one: " STATE);
}

static void test_keys(void)
{
    begin("one two\nthree", NULL);
    CHECK(key(AKEYCODE_DPAD_RIGHT, 0) && is(1, 1) && key(AKEYCODE_DPAD_DOWN, 0) && is(9, 9), "right, down: " STATE);
    CHECK(key(AKEYCODE_DPAD_UP, AMETA_SHIFT_ON) && is(9, 1), "up with shift: " STATE);
    CHECK(key(AKEYCODE_DPAD_RIGHT, 0) && is(9, 9), "right lets go at the end: " STATE);
    CHECK(key(AKEYCODE_MOVE_HOME, 0) && is(8, 8) && key(AKEYCODE_MOVE_END, AMETA_SHIFT_ON) && is(8, 13), "home, end: " STATE);
    CHECK(key(AKEYCODE_Q, 0) && !strcmp(text, "one two\nq") && is(9, 9), "a letter over it: " STATE);
    CHECK(key(AKEYCODE_DEL, 0) && key(AKEYCODE_DEL, 0) && !strcmp(text, "one two") && is(7, 7), "backspace: " STATE);
    CHECK(key(AKEYCODE_A, AMETA_CTRL_ON) && is(0, 7) && !shown("MENU CUT") && key(AKEYCODE_X, AMETA_CTRL_ON) && !*text, "ctrl-A, X: " STATE);
    CHECK(key(AKEYCODE_V, AMETA_CTRL_ON) && key(AKEYCODE_ENTER, 0) && key(AKEYCODE_V, AMETA_CTRL_ON)
          && !strcmp(text, "one two\none two"), "ctrl-V, enter: " STATE);
    long_press(0, 0);
    CHECK(key(AKEYCODE_FORWARD_DEL, 0) && !strcmp(text, " two\none two") && is(0, 0), "delete: " STATE);
    CHECK(key(AKEYCODE_FORWARD_DEL, 0) && text[0] == 't' && key(AKEYCODE_DEL, 0) && text[0] == 't', "at the start: " STATE);
    long_press(0, 0);
    CHECK(key(AKEYCODE_BACK, 0) && ed.cur == ed.sel && !key(AKEYCODE_BACK, 0), "BACK: " STATE);
    begin("ab", on_enter);
    CHECK(key(AKEYCODE_ENTER, 0) && entered == 1 && !strcmp(text, "ab") && changes == 0, "enter in a single line: " STATE);
}

/* the on-screen keyboard, as jni.c passes on what it did */
static void test_typed(void)
{
    int len, cur, sel;
    begin("first\nteh w\xc3\xb6rld\nlast", NULL);
    ed.cur = ed.sel = 9;
    const char *s = capk__edit_text(&ed, &len, &cur, &sel);
    CHECK(s == text + 6 && len == 10 && cur == 3 && sel == 3, "it sees %d bytes at %d, the cursor at %d", len, (int)(s - text), cur);
    capk__edit_typed(&app, &ed, 1, 3, "he ", 4, 4);
    CHECK(!strcmp(text, "first\nthe  w\xc3\xb6rld\nlast") && is(10, 10), "a correction: " STATE);
    capk__edit_typed(&app, &ed, 5, 5, "", 5, 11);
    CHECK(ed.cur != ed.sel, "the keyboard's own selection: " STATE);
    ed.sel = 2; ed.cur = 13;                           /* inside the two bytes of an o with dots */
    capk__edit_text(&ed, &len, &cur, &sel);
    CHECK(is(2, 12) && sel == 2 && len == 17, "over two lines, in whole characters: " STATE);
    capk__edit_typed(&app, &ed, 2, 12, "X", 3, 3);
    CHECK(!strcmp(text, "fiX\xc3\xb6rld\nlast") && is(3, 3), "a letter over it: " STATE);
    capk__edit_typed(&app, &ed, 3, 3, "\n", 4, 4);
    CHECK(!strcmp(text, "fiX\n\xc3\xb6rld\nlast") && is(4, 4), "enter: " STATE);
    ed.cur = ed.sel = 500;                              /* an app that changed the text under it */
    *text = 0;
    capk__edit_text(&ed, &len, &cur, &sel);
    CHECK(is(0, 0) && len == 0, "past the end: " STATE);
}

/* a list, with a mark that the cursor stays out of, as notes has */
static int mark(int at) { return !strncmp(text + at, "[ ] ", 4) ? 4 : 0; }
static void test_marks(void)
{
    begin("title\n[ ] one\n[ ] two", NULL);
    ed.mark = mark;
    capk_edit_select(&app, &ed, 7, 7);
    CHECK(is(10, 10), "inside a mark: " STATE);
    CHECK(key(AKEYCODE_DPAD_LEFT, 0) && is(5, 5) && key(AKEYCODE_DPAD_RIGHT, 0) && is(10, 10), "left, right: " STATE);
    long_press(5, 1);
    CHECK(is(10, 13), "its word: " STATE);
    capk_edit_select(&app, &ed, 11, 19);
    key(AKEYCODE_DEL, 0);
    CHECK(!strcmp(text, "title\n[ ] owo"), "two todos joined: " STATE);
}

/* a long text scrolls: with the cursor, with a finger, and while a handle is held past the edge */
static void test_scroll(void)
{
    begin("0\n1\n2\n3\n4\n5\n6\n7\n8\n9\na\nb\nc\nd\ne\nf", NULL);
    down(cx(0), cy(5));
    for (int i = 1; i <= 6; i++) move(cx(0), cy(5) - (float)(i * LH));
    up(cx(0), cy(5) - 6 * LH);
    CHECK(ed.scroll_y > 4 * LH && ed.scroll_y <= 6 * LH && ed.cur == 0, "dragged %d", ed.scroll_y);
    ed.scroll_y = 0;
    frame();
    long_press(0, 2);
    capk_box b;
    NEED(find("SELECTION END", &b), "no handle");
    float x = (float)(b.x + 5), y = (float)(b.y + 5);
    down(x, y);
    move(x, cy(11) + LH);
    for (int i = 0; i < 20; i++) { ring(); frame(); }
    up(x, cy(11) + LH);
    CHECK(ed.sel == 4 && ed.cur >= 30 && ed.scroll_y == 6 * LH, "held past the bottom: " STATE);
    CHECK(shown("MENU CUT") && !shown("SELECTION START") && shown("SELECTION END"), "the end in sight alone");
    stopped = 0;

    begin("https://example.com/a/rather/long/address/that/goes/on", on_enter);
    capk_edit_select(&app, &ed, (int)strlen(text), (int)strlen(text));
    frame();
    capk_box at = capk_edit_place(&ed, ed.cur);
    CHECK(ed.nrows == 1 && at.x <= box.x + box.w && at.x > box.x + box.w - 3 * CW, "the end of a line at %d", at.x);
    long_press((at.x - box.x) / CW - 1, 4);
    CHECK(ed.cur != ed.sel && !strncmp(text + ed.sel, "on", 2), "the last word: " STATE);
    for (int y0 = 0; y0 < 800; y0++)                       /* all the text is in its box */
        for (int x0 = 0; x0 < 600; x0++)
            if (px[y0 * 600 + x0] == RGB(255, 255, 255) && !capk_inside(box, (float)x0, (float)y0)) {
                ed.menu = 0; frame();
                CHECK(px[y0 * 600 + x0] != RGB(255, 255, 255), "text drawn at %d, %d, outside its box", x0, y0);
                y0 = 800;
                break;
            }
}

/* what is one character to a person is one to the cursor: a thumb with a skin tone (8 bytes), an e
   and its accent (3). Without an emoji font here, the thumb and the tone are a box each. */
static void test_characters(void)
{
#define THUMB "\U0001F44D\U0001F3FD"
    begin("a" THUMB "e\u0301b", NULL);
    int stops[] = { 1, 9, 12, 13 };
    ed.cur = ed.sel = 0;
    for (int i = 0; i < 4; i++) { key(AKEYCODE_DPAD_RIGHT, 0); CHECK(is(stops[i], stops[i]), "right: " STATE); }
    for (int i = 2; i >= 0; i--) { key(AKEYCODE_DPAD_LEFT, 0); CHECK(is(stops[i], stops[i]), "left: " STATE); }
    key(AKEYCODE_FORWARD_DEL, 0);
    CHECK(!strcmp(text, "ae\u0301b") && is(1, 1), "deleted whole: " STATE);
    begin("a" THUMB "e\u0301b", NULL);
    ed.cur = ed.sel = 12;
    key(AKEYCODE_DEL, 0);
    key(AKEYCODE_DEL, 0);
    CHECK(!strcmp(text, "ab") && is(1, 1), "backspace, twice: " STATE);
    begin("see" THUMB THUMB "it", NULL);
    long_press(4, 0);
    CHECK(is(3, 11), "a long press takes one of them: " STATE);
    long_press(5, 0);
    CHECK(is(11, 19), "and the next: " STATE);
    long_press(2, 0);
    CHECK(is(0, 3), "and the word by them: " STATE);
    begin("日本語のテスト。", NULL);                     /* a run of one script; here each is a box */
    long_press(1, 0);
    CHECK(is(0, 9), "a long press on Chinese characters: " STATE);
    long_press(3, 0);
    CHECK(is(9, 12), "on the hiragana after them: " STATE);
    long_press(5, 0);
    CHECK(is(12, 21), "on katakana: " STATE);
    begin("a" THUMB "b", NULL);
    for (int x = 0; x < 6; x++) {                       /* a tap never lands inside it */
        down(cx(x), cy(0)); up(cx(x), cy(0));
        CHECK(ed.cur == 0 || ed.cur == 1 || ed.cur == 9 || ed.cur == 10, "a tap: " STATE);
    }
    ed.cur = ed.sel = 5;                                /* as a keyboard that counts code points could put it */
    capk__edit_typed(&app, &ed, 5, 5, "x", 6, 6);
    CHECK(!strcmp(text, "a\U0001F44Dx\U0001F3FD" "b") && is(6, 6), "typed in the middle of it: " STATE);
}

int main(void)
{
    app.width = 600; app.height = 800; app.dpi = 160;
    test_touch();
    test_menu();
    test_keys();
    test_typed();
    test_characters();
    test_marks();
    test_scroll();
    free(ed.rows);
    if (fails) { printf("edit: %d of %d checks failed\n", fails, checks); return 1; }
    printf("edit: all %d checks passed\n", checks);
    return 0;
}
