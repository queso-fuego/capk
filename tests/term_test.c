/* Host-side test of apps/term under ASan/UBSan, all of it: what the terminal makes of the bytes it is given
 * (vt.c), whole or damaged; and the app with a real shell, this machine's, on a real pseudo-terminal, and
 * the touches, the looper and the clipboard faked.
 *   term_test DIR MONO BOLD       its screens go to DIR/NAME.png */
#define TEST "term"
#include "check.h"
#include "../apps/term/main.c"
#define AMotionEvent_getX one_finger_getX           /* here there can be two */
#include "phone.h"
#undef AMotionEvent_getX
#include <android/looper.h>
#include <poll.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- the runtime and Android */
static char clip[4000];
static int toasts, buzzes, keyboard_shown, saves;
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; toasts++; }
int capk_vibrate(capk_app *a, int ms) { (void)a; (void)ms; buzzes++; return 0; }
int capk_clipboard_set(capk_app *a, const char *s) { (void)a; snprintf(clip, sizeof clip, "%s", s); return 0; }
char *capk_clipboard_get(capk_app *a) { (void)a; return strdup(clip); }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { a->animating = on; }
int64_t capk_now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
void capk_keyboard(capk_app *a, int show, capk_edit *e) { (void)e; a->keyboard_up = keyboard_shown = show; a->keyboard_height = show ? 900 : 0; }
int capk_key_char(capk_app *a, const AInputEvent *e) { (void)a; return e->key == AKEYCODE_A ? 'a' : 0; }
int capk_save(capk_app *a, const char *n, const void *d, size_t size) { (void)a; (void)d; (void)size; if (!strcmp(n, "term.state")) saves++; return 0; }
void *capk_load(capk_app *a, const char *n, size_t *size) { (void)a; (void)n; *size = 0; return NULL; }
int capk_load_into(capk_app *a, const char *n, void *d, size_t size) { (void)a; (void)n; (void)d; (void)size; return 0; }

static void (*life)(int);
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
static int asked_for, notices, noticed, stays_awake;    /* what the notification says, while there is one */
static char notice_title[100];
int capk_permission(capk_app *a, const char *name, int ask) { (void)a; (void)name; asked_for += ask; return 0; }
int capk_background(capk_app *a, const capk_notice *n, int awake)
{
    (void)a;
    noticed = n != NULL;
    notices += noticed;
    stays_awake = awake;
    if (n) snprintf(notice_title, sizeof notice_title, "%s", n->title);
    return 0;
}

static int meta;
static struct { float x, y; } second;
static int fingers = 1;
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { (void)e; return capk_now_ns(); }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { return i ? second.x : e->x; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 1; }
size_t AMotionEvent_getPointerCount(const AInputEvent *e) { (void)e; return (size_t)fingers; }
int32_t AKeyEvent_getMetaState(const AInputEvent *e) { (void)e; return meta; }

/* the timers fire when the test says so; the looper is poll */
static capk_timer *timers[8];
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data)
{
    (void)ms;
    int i = 0;
    while (timers[i] && timers[i] != t) i++;
    timers[i] = t;
    t->on = 1; t->fn = fn; t->data = data;
    return 0;
}
void capk_timer_stop(capk_timer *t) { t->on = 0; }
static void fire(capk_timer *t) { if (t->on) { t->on = 0; t->fn(t->data); } }

enum { FDS = 16 };
static struct { int fd, events; ALooper_callbackFunc fn; void *data; } watched[FDS];    /* fn NULL: a free place */
ALooper *ALooper_forThread(void) { return NULL; }
int ALooper_removeFd(ALooper *l, int f)
{
    (void)l;
    for (int i = 0; i < FDS; i++) if (watched[i].fn && watched[i].fd == f) watched[i].fn = NULL;
    return 1;
}
int ALooper_addFd(ALooper *l, int f, int ident, int events, ALooper_callbackFunc fn, void *data)
{
    (void)ident;
    ALooper_removeFd(l, f);
    int i = 0;
    while (watched[i].fn) i++;
    watched[i].fd = f; watched[i].events = events; watched[i].fn = fn; watched[i].data = data;
    return 1;
}
static int watching(void) { int n = 0; for (int i = 0; i < FDS; i++) n += watched[i].fn != NULL; return n; }

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct { capk_call *work, *done; void *data; int ready, ran; } job;
static job jobs[64];
static void *run_job(void *p)
{
    job *j = p;
    j->work(j->data);
    pthread_mutex_lock(&lock);
    j->ready = 1;
    pthread_mutex_unlock(&lock);
    return NULL;
}
int capk_thread(capk_call *work, capk_call *done, void *data)
{
    int i = 0;
    while (jobs[i].work) i++;
    jobs[i] = (job){ work, done, data, 0, 0 };
    pthread_t t;
    pthread_create(&t, NULL, run_job, &jobs[i]);
    pthread_detach(t);
    return 0;
}

static void turn(int ms)                            /* the looper, once */
{
    struct pollfd p[FDS];
    for (int i = 0; i < FDS; i++)
        p[i] = (struct pollfd){ watched[i].fn ? watched[i].fd : -1, (short)((watched[i].events & ALOOPER_EVENT_INPUT ? POLLIN : 0) | (watched[i].events & ALOOPER_EVENT_OUTPUT ? POLLOUT : 0)), 0 };
    if (poll(p, FDS, ms) > 0)
        for (int i = 0; i < FDS; i++) {
            int r = p[i].revents, ev = (r & POLLIN ? ALOOPER_EVENT_INPUT : 0) | (r & POLLOUT ? ALOOPER_EVENT_OUTPUT : 0) | (r & POLLHUP ? ALOOPER_EVENT_HANGUP : 0);
            ALooper_callbackFunc fn = watched[i].fn;
            if (r && fn && watched[i].fd == p[i].fd && !fn(p[i].fd, ev, watched[i].data) && watched[i].fd == p[i].fd) watched[i].fn = NULL;
        }
    for (int i = 0; i < 64; i++) {
        pthread_mutex_lock(&lock);
        int now = jobs[i].ready && !jobs[i].ran;
        if (now) jobs[i].ran = 1;
        pthread_mutex_unlock(&lock);
        if (now) jobs[i].done(jobs[i].data);
    }
}

/* ---- the terminal alone */
static char said[4000];
static void hear(void *user, const char *s, size_t n) { (void)user; size_t k = strlen(said); if (k + n < sizeof said) { memcpy(said + k, s, n); said[k + n] = 0; } }

static vt v;
static void make(int cols, int rows)
{
    vt_free(&v);
    v = (vt){ .send = hear, .ink = 0x102030, .paper = 0xffffff };
    if (vt_open(&v, cols, rows)) { puts("no memory"); exit(1); }
    *said = 0;
}
static void put(const char *s) { vt_put(&v, s, strlen(s)); }

/* the screen's rows, a / after each but the last, without the empty ones at the end */
static const char *grid(const vt *t)
{
    static char s[20000];
    int n = 0;
    for (int y = 0; y < t->rows; y++) {
        char *r = vt_text(t, 0, y, t->cols, y);
        n += snprintf(s + n, sizeof s - (size_t)n, "%s%s", r, y < t->rows - 1 ? "/" : "");
        free(r);
    }
    while (n && s[n - 1] == '/') s[--n] = 0;
    return s;
}
#define SHOWS(want) CHECK(!strcmp(grid(&v), want), "the screen has \"%s\", not \"%s\"", grid(&v), want)
#define AT(cx, cy) CHECK(v.cur.x == (cx) && v.cur.y == (cy), "the cursor is at %d,%d, not %d,%d", v.cur.x, v.cur.y, cx, cy)
#define SAID(want) do { CHECK(!strcmp(said, want), "it answers \"%s\"", *said ? said + 1 : said); *said = 0; } while (0)

static void test_text(void)
{
    make(10, 4);
    put("hello\r\nworld"); SHOWS("hello/world"); AT(5, 1);
    put("\rW\b\bw"); SHOWS("hello/world"); AT(1, 1);
    make(5, 3);
    put("abcde"); SHOWS("abcde"); AT(4, 0);                         /* the row is full: the next one waits */
    CHECK(v.cur.late, "the cursor is not past the full row");
    put("f"); SHOWS("abcde/f"); CHECK(vt_wraps(&v, 0) && !vt_wraps(&v, 1), "which rows go on is wrong");
    put("\r\n1\r\n2\r\n3"); SHOWS("1/2/3");
    CHECK(v.page[0].hist == 2 && v.total == 2, "%d rows of history, %lld in all", v.page[0].hist, (long long)v.total);
    char *s = vt_text(&v, 0, -2, 5, 2);
    CHECK(!strcmp(s, "abcdef\n1\n2\n3"), "all of it is \"%s\"", s);
    free(s);
    put("\033[?7l\r\nabcdefgh"); SHOWS("2/3/abcdh");                /* no wrapping */
    make(10, 3);
    put("a\tb\r\n\033[3g\tc"); SHOWS("a       b/         c");
    put("\r\033[4C\033H\r\tx"); CHECK(v.cur.x == 5, "a tab stop that was set is not used");
    /* UTF-8: whole, in pieces, wide, broken */
    make(10, 3);
    put("\xc3"); put("\xa9t\xc3\xa9 "); put("\xe6\x97"); put("\xa5!"); SHOWS("\xc3\xa9t\xc3\xa9 \xe6\x97\xa5!"); AT(7, 0);
    put("\r\n\xff" "a\xc3" "b\xe0\x80\x80" "c\xed\xa0\x80"); SHOWS("\xc3\xa9t\xc3\xa9 \xe6\x97\xa5!/\xef\xbf\xbd" "a\xef\xbf\xbd" "b\xef\xbf\xbd" "c\xef\xbf\xbd");
    make(4, 3);
    put("abc\xe6\x97\xa5"); SHOWS("abc/\xe6\x97\xa5"); AT(2, 1);    /* a wide one does not fit in the last cell */
    char *w = vt_text(&v, 0, 0, 4, 1);
    CHECK(!strcmp(w, "abc\xe6\x97\xa5"), "the line reads \"%s\"", w);
    free(w);
    put("\033[2;2Hx"); SHOWS("abc/ x");                             /* half of it overwritten: it is gone */
    put("\033[3;1H\xe6\x97\xa5\033[3;1Hy"); SHOWS("abc/ x/y");
    CHECK(vt_width(0x301) == 0 && vt_width('a') == 1 && vt_width(0x4e00) == 2 && vt_width(0x1f600) == 2 && vt_width(0x2500) == 1, "a character's width");
    make(10, 2);
    put("\033(0lqk\033(B l\016q\033)0q\017q"); SHOWS("\xe2\x94\x8c\xe2\x94\x80\xe2\x94\x90 lq\xe2\x94\x80q");   /* DEC's lines */
}

static void test_moves(void)
{
    make(10, 5);
    put("\033[3;4Hx"); AT(4, 2);
    put("\033[A\033[2D"); AT(2, 1);
    put("\033[99B\033[99C"); AT(9, 4);
    put("\033[H"); AT(0, 0);
    put("\033[3d\033[5G"); AT(4, 2);
    put("\0337\033[H\0338"); AT(4, 2);
    make(6, 4);
    put("111111\r\n222222\r\n333333\r\n444444");
    put("\033[2;3H\033[K"); SHOWS("111111/22/333333/444444");
    put("\033[1K"); SHOWS("111111//333333/444444");
    put("\033[3;2H\033[2P"); SHOWS("111111//3333/444444");
    put("\033[2@"); SHOWS("111111//3  333/444444");
    put("\033[2X"); SHOWS("111111//3  333/444444");
    put("\033[2;1H\033[M"); SHOWS("111111/3  333/444444");
    put("\033[2L"); SHOWS("111111///3  333");
    CHECK(!v.page[0].hist, "lines cut out are in the history");
    put("\033[J"); SHOWS("111111");
    put("\033[2J"); SHOWS("");
    put("\033[Hab\033[3b"); SHOWS("abbbb");
    put("\033[4h\033[1;2HX\033[4l"); SHOWS("aXbbbb");
    /* a region that scrolls, and what lies outside of it */
    make(3, 5);
    put("a\r\nb\r\nc\r\nd\r\ne\033[2;4r"); AT(0, 0);
    put("\033[4;1H\n"); SHOWS("a/c/d//e");
    CHECK(!v.page[0].hist, "a region in the middle has history");
    put("\033[2;1H\033M"); SHOWS("a//c/d/e");
    put("\033[S"); SHOWS("a/c/d//e");
    put("\033[2T"); SHOWS("a///c/e");
    put("\033[?6h\033[1;1Hz"); SHOWS("a/z//c/e");
    put("\033[99;1Hy"); SHOWS("a/z//y/e");
    put("\033[?6l\033[1;4r\033[4;1H\nw"); SHOWS("z//y/w/e");         /* from the top: history, and the last row stays */
    CHECK(v.page[0].hist == 1, "a region from the top has no history");
    put("\033[3J"); CHECK(!v.page[0].hist, "the history cannot be cleared");
    put("\033c"); SHOWS(""); CHECK(v.bottom == 4 && !v.top, "a reset leaves the region");
}

static uint32_t fg(int x) { return vt_row(&v, 0)[x].fg; }
static uint32_t bg(int x) { return vt_row(&v, 0)[x].bg; }
static uint32_t at_(int x) { return vt_row(&v, 0)[x].ch & ~(uint32_t)VT_CHAR; }
static void test_looks(void)
{
    make(40, 2);
    put("\033[1;31ma\033[22mb\033[38;5;200;4mc\033[38;2;1;2;3;24md\033[38:2::4:5:6me\033[48:5:7mf\033[0mg\033[97;104mh\033[39;49mi\033[4:3mj\033[4:0mk\033[7;9;3;2ml\033[mm");
    CHECK(fg(0) == (VT_INDEX | 1) && at_(0) == VT_BOLD, "a is not red and bold");
    CHECK(fg(1) == (VT_INDEX | 1) && !at_(1), "b is not red only");
    CHECK(fg(2) == (VT_INDEX | 200) && at_(2) == VT_UNDER, "c is not color 200, underlined");
    CHECK(fg(3) == (VT_RGB | 0x010203) && !at_(3), "d is not a color of its own: %x", fg(3));
    CHECK(fg(4) == (VT_RGB | 0x040506), "e is not, with colons: %x", fg(4));
    CHECK(bg(5) == (VT_INDEX | 7) && fg(5) == (VT_RGB | 0x040506), "f's background");
    CHECK(!fg(6) && !bg(6), "g has a color");
    CHECK(fg(7) == (VT_INDEX | 15) && bg(7) == (VT_INDEX | 12), "h is not bright");
    CHECK(!fg(8) && !bg(8), "i has a color");
    CHECK(at_(9) == VT_UNDER && !at_(10), "a curly underline, and its end");
    CHECK(at_(11) == (VT_INVERSE | VT_STRIKE | VT_ITALIC | VT_DIM) && !at_(12), "l");
    put("\033[2;1H\033[44m\033[K"); CHECK(vt_row(&v, 1)[20].bg == (VT_INDEX | 4), "what is erased is not in the background's color");
    put("\033[38;5m\033[38m\033[48;2;1m\033[38;5;999mx");           /* cut short: nothing bad */
}

static void test_answers(void)
{
    make(20, 5);
    put("\033[3;7H\033[6n"); SAID("\033[3;7R");
    put("\033[5n"); SAID("\033[0n");
    put("\033[c"); SAID("\033[?62;22c");
    put("\033[>c"); SAID("\033[>0;276;0c");
    put("\033[?2004$p\033[?2004h\033[?2004$p\033[?4711$p"); SAID("\033[?2004;2$y\033[?2004;1$y\033[?4711;0$y");
    put("\033]11;?\007"); SAID("\033]11;rgb:ffff/ffff/ffff\033\\");
    put("\033]10;?\033\\"); SAID("\033]10;rgb:1010/2020/3030\033\\");
    put("\033]0;a title\007"); CHECK(!strcmp(v.title, "a title"), "the title is %s", v.title);
    put("\033]2;caf\xc3\xa9\033\\x"); CHECK(!strcmp(v.title, "caf\xc3\xa9"), "the title is %s", v.title);
    put("\033]52;c;?\007\033P+q544e\033\\\033_x\033\\\033[21t"); SAID("");                          /* no clipboard, no title told */
    CHECK(vt_row(&v, 2)[7].ch == 0 && (vt_row(&v, 2)[6].ch & VT_CHAR) == 'x', "a string is written on the screen: %s", grid(&v));
    unsigned bells = v.bells;
    put("\007"); CHECK(v.bells == bells + 1, "no bell");
    char s[400] = "\033]2;";
    for (int i = 0; i < 100; i++) strcat(s, "\xc3\xa9");
    put(s); put("\007");
    size_t n = strlen(v.title);
    CHECK(n % 2 == 0 && n > 100, "a long title is cut in a character: %zu bytes", n);

    /* the alternate screen comes and goes, and leaves the main one as it was */
    make(8, 3);
    put("one\r\ntwo\033[?1049h"); SHOWS(""); put("\033[Hvi\r\n\n\n\n\n");
    CHECK(!v.page[1].hist && !v.page[0].hist, "the alternate screen has history");
    put("\033[?1049l"); SHOWS("one/two"); AT(3, 1);
}

static void test_keys(void)
{
    make(80, 24);
    char s[VT_KEY + 1];
    struct { int key, mods; const char *want; } t[] = {
        { VT_UP, 0, "\033[A" }, { VT_LEFT, VT_CTRL, "\033[1;5D" }, { VT_HOME, 0, "\033[H" }, { VT_END, VT_SHIFT, "\033[1;2F" },
        { VT_PGUP, 0, "\033[5~" }, { VT_DEL, VT_CTRL, "\033[3;5~" }, { VT_F1, 0, "\033OP" }, { VT_F1 + 4, 0, "\033[15~" }, { VT_F12, 0, "\033[24~" },
        { VT_TABKEY, VT_SHIFT, "\033[Z" }, { VT_ENTER, 0, "\r" }, { VT_BACK, 0, "\177" }, { VT_ENTER, VT_ALT, "\033\r" },
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        s[vt_key(&v, t[i].key, t[i].mods, s)] = 0;
        CHECK(!strcmp(s, t[i].want), "key %d with %d sends %s", t[i].key, t[i].mods, s + 1);
    }
    put("\033[?1h");
    s[vt_key(&v, VT_UP, 0, s)] = 0; CHECK(!strcmp(s, "\033OA"), "an arrow in application mode");
    CHECK(vt_char('c', VT_CTRL, s) == 1 && *s == 3, "ctrl c"); CHECK(vt_char('[', VT_CTRL, s) == 1 && *s == 27, "ctrl [");
    CHECK(vt_char(' ', VT_CTRL, s) == 1 && *s == 0, "ctrl space"); CHECK(vt_char('b', VT_ALT, s) == 2 && !memcmp(s, "\033b", 2), "alt b");
    CHECK(vt_char(0x20ac, 0, s) == 3 && !memcmp(s, "\xe2\x82\xac", 3), "a euro");
    CHECK(!vt_mouse(&v, 0, 1, 2, 3, s), "a mouse that nobody asked for");
    put("\033[?1000h"); CHECK(vt_mouse(&v, 0, 1, 2, 3, s) == 6 && !memcmp(s, "\033[M #$", 6), "a click, the old way");
    put("\033[?1006h"); s[vt_mouse(&v, 65, 1, 2, 3, s)] = 0; CHECK(!strcmp(s, "\033[<65;3;4M"), "the wheel: %s", s + 1);
    size_t n;
    char *p = vt_paste(&v, "a\nb\r\nc\033[201~\x03" "d\xc2\x9b" "\xc3\xa9", &n);
    CHECK(!strcmp(p, "a\rb\rc[201~d\xc3\xa9"), "a paste is %s", p); free(p);
    put("\033[?2004h"); p = vt_paste(&v, "x\033[201~y", &n); CHECK(!strcmp(p, "\033[200~x[201~y\033[201~") && n == strlen(p), "a paste in brackets is %s", p + 1); free(p);
}

static char *whole(const vt *t) { return vt_text(t, 0, -t->page[t->alt].hist, t->cols, t->rows - 1); }
static void test_resize(void)
{
    make(10, 4);
    put("0123456789abcdefghij\r\nxy\r\n$ ls"); AT(4, 3);
    vt_resize(&v, 7, 4); SHOWS("789abcd/efghij/xy/$ ls"); AT(4, 3);
    vt_resize(&v, 20, 4); SHOWS("0123456789abcdefghij/xy/$ ls"); AT(4, 2);
    vt_resize(&v, 10, 4); SHOWS("0123456789/abcdefghij/xy/$ ls"); AT(4, 3);
    /* the keyboard comes and goes */
    make(10, 6);
    put("1\r\n2\r\n3\r\n4\r\n5\r\n6");
    vt_resize(&v, 10, 3); SHOWS("4/5/6"); AT(1, 2); CHECK(v.page[0].hist == 3, "%d rows went up", v.page[0].hist);
    vt_resize(&v, 10, 6); SHOWS("1/2/3/4/5/6"); AT(1, 5); CHECK(!v.page[0].hist && !v.total, "they did not come back");
    put("\033[H\033[2J$ "); vt_resize(&v, 10, 3); SHOWS("$"); vt_resize(&v, 10, 6); SHOWS("$"); AT(2, 0);
    /* cleared with a history: it stays out of sight */
    make(10, 4);
    put("1\r\n2\r\n3\r\n4\r\n5\r\n6\033[H\033[2J$ "); vt_resize(&v, 10, 2); vt_resize(&v, 10, 5); SHOWS("$"); AT(2, 0); CHECK(v.page[0].hist == 2, "history: %d", v.page[0].hist);
    /* wide ones at the edge, and a full row with the cursor after it */
    make(5, 3);
    put("ab\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5"); SHOWS("ab\xe6\x97\xa5/\xe6\x97\xa5\xe6\x97\xa5");
    vt_resize(&v, 8, 3); SHOWS("ab\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5"); CHECK(v.cur.late, "the cursor is not after the last"); put("c"); SHOWS("ab\xe6\x97\xa5\xe6\x97\xa5\xe6\x97\xa5/c");
    /* spaces that a shell wrote after its line are no rows of their own, but for a color's */
    make(20, 5);
    put("$ ls                \r\nout\r\n\033[44m          \033[0m\r\n"); vt_resize(&v, 6, 5); SHOWS("$ ls/out/      "); AT(0, 4);
    /* in an editor: the main screen is wrapped anew behind it */
    make(10, 3);
    put("0123456789ab\r\n$ \033[?1049h\033[HEDIT"); vt_resize(&v, 6, 3); SHOWS("EDIT"); put("\033[?1049l"); SHOWS("012345/6789ab/$"); AT(2, 2);

    /* the text is the same at any size, however it got there */
    srand(1);
    make(30, 10);
    for (int i = 0; i < 400; i++) {
        char s[200];
        int n = rand() % 90, k = 0;
        for (int j = 0; j < n; j++) {
            if (rand() % 9 == 0) k += sprintf(s + k, "\xe6\x97\xa5"), j++;
            else s[k++] = (char)('a' + rand() % 26);
        }
        s[k] = 0;
        put(s); put("\r\n");
    }
    char *was = whole(&v);
    for (int i = 0; i < 150; i++) {
        vt_resize(&v, 20 + rand() % 120, 1 + rand() % 40);
        char *is = whole(&v);
        size_t n = strlen(was), m = strlen(is);
        while (n && was[n - 1] == '\n') n--;
        while (m && is[m - 1] == '\n') m--;
        CHECK(n == m && !memcmp(is, was, n), "at %d x %d the text is another (%zu bytes, not %zu)", v.cols, v.rows, m, n);
        CHECK(v.cur.y < v.rows && v.cur.x == 0, "the cursor is at %d,%d of %d x %d", v.cur.x, v.cur.y, v.cols, v.rows);
        free(is);
        if (fails) break;
    }
    free(was);
    /* the history is full, and what falls out is the oldest */
    make(8, 5);
    for (int i = 0; i < VT_HISTORY + 100; i++) { char s[20]; snprintf(s, sizeof s, "%d\r\n", i); put(s); }
    CHECK(v.page[0].hist == VT_HISTORY && v.total == VT_HISTORY + 96, "%d rows, %lld in all", v.page[0].hist, (long long)v.total);
    CHECK((vt_row(&v, -VT_HISTORY)[0].ch & VT_CHAR) == '9' && (vt_row(&v, -VT_HISTORY)[1].ch & VT_CHAR) == '6', "the oldest is not 96");
    vt_resize(&v, 3, 7); vt_resize(&v, 90, 50);
    CHECK(v.page[0].hist <= VT_HISTORY, "too much history");
}

/* whatever comes: nothing out of bounds, no half of a wide character left */
static void test_noise(void)
{
    static const char *const parts[] = { "\033[", "\033]", "\033P", "\033", "\r\n", "\n", "\t", "\b", "\033[?1049h", "\033[?1049l", "\033[?6h",
        "\033[2;5r", "\033M", "\033D", "\033[L", "\033[3M", "\033[7@", "\033[2P", "\xe6\x97\xa5", "\xf0\x9f\x98\x80", "\xc3", "hello world",
        "\033[r", "\033[5S", "\033[4T", "\033[J", "\033[1J", "\033[1K", "\033[99999b", "\033[4h", "\033[4l", "\033[?7l", "\033[?7h", "\0337", "\0338", "\033[9X", "\033#8", "\033c", "\033[!p" };
    srand(2);
    make(12, 6);
    v.send = NULL;
    for (int i = 0; i < 60000 && !fails; i++) {
        char s[24];
        int k = rand() % 10;
        if (k < 6) put(parts[(size_t)rand() % (sizeof parts / sizeof *parts)]);
        else if (k < 8) { int n = rand() % 24; for (int j = 0; j < n; j++) s[j] = (char)rand(); vt_put(&v, s, (size_t)n); }
        else if (k == 8) { snprintf(s, sizeof s, "\033[%d;%d%c", rand() % 20, rand() % 20, '@' + rand() % 62); put(s); }
        else if (rand() % 20 == 0) vt_resize(&v, 2 + rand() % 40, 1 + rand() % 20);
        CHECK(v.cur.x >= 0 && v.cur.x < v.cols && v.cur.y >= 0 && v.cur.y < v.rows && v.top <= v.bottom && v.bottom < v.rows, "the cursor or the region is out of the screen");
        for (int y = 0; y < v.rows; y++) {
            const vt_cell *c = vt_row(&v, y);
            for (int x = 0; x < v.cols; x++) {
                int whole_ = !(c[x].ch & VT_WIDE) || (x + 1 < v.cols && c[x + 1].ch & VT_TAIL);
                int led = !(c[x].ch & VT_TAIL) || (x && c[x - 1].ch & VT_WIDE);
                CHECK(whole_ && led, "step %d: half of a wide character at %d,%d", i, x, y);
                if (fails) return;
            }
        }
        if (i % 50 == 0) { int x0 = rand() % v.cols, y0 = rand() % v.rows, x1, y1; vt_word(&v, &x0, &y0, &x1, &y1); free(vt_text(&v, x0, y0, x1, y1)); free(whole(&v)); }
    }
}

/* ---- the app */
static void touch(int act, float x, float y) { AInputEvent e = { .x = x, .y = y, .action = act }; app_input(&fake, &e); }
static void tap(float x, float y) { touch(AMOTION_EVENT_ACTION_DOWN, x, y); touch(AMOTION_EVENT_ACTION_UP, x, y); }
static void tap_on(const char *name)
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++)
        if (!strcmp(label, name)) { tap((float)(b.x + b.w / 2), (float)(b.y + b.h / 2)); return; }
    CHECK(0, "there is no %s", name);
}
static void key(int code, int with) { meta = with; AInputEvent e = { .key = code, .action = AKEY_EVENT_ACTION_DOWN }; app_input(&fake, &e); meta = 0; }
static void settle(void)                             /* a shell that asks where the cursor is loses what is typed ahead */
{
    unsigned was;
    do { was = front->term.changes; turn(25); turn(25); } while (front->term.changes != was);
}
static void type_in(const char *s) { settle(); capk__edit_typed(&fake, &field, 0, 0, s, (int)strlen(s), (int)strlen(s)); }
static int wait_text(const char *want)              /* until it is on the screen or in the history */
{
    for (int i = 0; i < 300; i++) {
        char *s = whole(&front->term);
        int has = strstr(s, want) != NULL;
        free(s);
        if (has) return 1;
        turn(10);
    }
    printf("     the screen: %s\n", grid(&front->term));
    return 0;
}
static void rest(void) { draw(); fire(&resting); draw(); }

static int has_text(const tab *t, const char *want) { char *s = whole(&t->term); int has = strstr(s, want) != NULL; free(s); return has; }
static int is_named(int i, const char *want)        /* the tab, before long */
{
    char s[128] = "";
    for (int k = 0; k < 150; k++) { tab_name(tabs[i], s, sizeof s); if (!strcmp(s, want)) return 1; turn(20); }
    printf("     tab %d is \"%s\"\n", i + 1, s);
    return 0;
}
static int drawn(const char *name)
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) if (!strcmp(label, name)) return 1;
    return 0;
}

static int busy_within(int want) { for (int i = 0; i < 100; i++) { if ((shell_busy(front->sh) > 0) == want) return 1; turn(20); } return 0; }
static void test_away(void)
{
    /* a shell that only waits is left to Android */
    CHECK(busy_within(0), "a shell with nothing in it is busy: %d", shell_busy(front->sh));
    life(0); CHECK(!noticed && !looking.on, "a waiting shell keeps the app going"); life(1); CHECK(!asked_for, "it asks for a permission");
    /* a program, until it ends */
    type_in("sleep 1.5\n"); CHECK(busy_within(1), "sleep does not count");
    CHECK(!noticed, "it goes on while it is on the screen");
    life(0); CHECK(noticed && stays_awake && !strcmp(notice_title, "sleep is running"), "left: %d, %s", noticed, notice_title);
    int n = notices; fire(&looking); CHECK(notices == n && noticed, "the same is told again");
    CHECK(busy_within(0), "sleep does not end"); fire(&looking); CHECK(!noticed && !looking.on, "it goes on after the last program");
    life(1); CHECK(!asked_for, "nothing was kept, and it asks");
    /* what the shell does by itself, with no program: a loop, and between its programs */
    type_in("i=0; while [ ! -e stop-it ]; do i=$((i+1)); done\n"); for (int i = 0; i < 20; i++) turn(20);
    CHECK(shell_busy(front->sh), "a loop does not count");
    life(0); CHECK(noticed, "a loop is not kept going"); life(1);
    type_in("\003"); CHECK(busy_within(0), "a loop that was ended counts");
    /* one behind the shell, a pipeline, one that was stopped; two shells */
    type_in("sleep 30 & sleep 31 | cat &\n"); for (int i = 0; i < 100 && shell_busy(front->sh) != 3; i++) turn(20);
    CHECK(shell_busy(front->sh) == 3, "%d programs behind, not 3", shell_busy(front->sh));
    life(0); CHECK(noticed && !strcmp(notice_title, "A program is running"), "behind: %s", notice_title);
    life(1); CHECK(!noticed && !looking.on && asked_for == 1, "back on the screen: %d, asked %d times", noticed, asked_for);
    add_tab(&fake); wait_text("$ "); type_in("printf '\\033[?1049h'; sleep 32\n"); CHECK(busy_within(1), "the second shell"); for (int i = 0; i < 50 && !front->term.alt; i++) turn(20);
    life(0); CHECK(noticed && stays_awake && !strcmp(notice_title, "Programs run in 2 shells"), "two: %s", notice_title);
    close_tab(tabs[0]); fire(&looking); CHECK(noticed && !stays_awake && !strcmp(notice_title, "sleep is running"), "a program that has the screen keeps the phone awake: %s", notice_title);
    life(1); CHECK(asked_for == 1, "it asks twice");
    tap_on("CTRL"); type_in("z"); CHECK(busy_within(0), "a stopped program counts");
    type_in("kill %1; printf '\\033[?1049l'\n"); for (int i = 0; i < 50 && front->term.alt; i++) turn(20);
    rest();
}

static void test_tabs(const char *home)
{
    char want[600];
    CHECK(ntabs == 1 && !drawn("SHELL 1"), "one shell has a row of tabs");
    int rows = front->term.rows;
    tab *one = front;
    mkdir("inner", 0700);
    type_in("cd inner; echo in-''one\n"); CHECK(wait_text("in-one"), "the first shell");
    /* a second one, in the same folder, and each has what is typed into it alone */
    tap_on("+");
    CHECK(ntabs == 2 && front == tabs[1] && front != one && front->sh && one->sh && front->sh != one->sh, "+ starts no other");
    rest(); CHECK(drawn("SHELL 1") && drawn("SHELL 2") && front->term.rows < rows && one->term.rows == front->term.rows, "the tabs take no room: %d, %d", front->term.rows, one->term.rows);
    type_in("PS1='$ '; pwd; echo in-''two\n"); snprintf(want, sizeof want, "%s/inner", home);
    CHECK(wait_text(want) && wait_text("in-two"), "it is not in the folder of the first");
    CHECK(!has_text(one, "in-two") && !has_text(front, "in-one"), "they share what is written");
    type_in("stty size\n"); snprintf(want, sizeof want, "%d %d", front->term.rows, front->term.cols); CHECK(wait_text(want), "its size");
    CHECK(is_named(0, "inner"), "a tab does not name the folder");
    type_in("cd ..; sleep 50\n"); CHECK(is_named(1, "sleep"), "a tab does not name the program");
    /* the other one goes on, is told of, and keeps what was looked at */
    tap_on("SHELL 1"); CHECK(front == one, "a tab does not come to the front");
    type_in("i=0; while [ $i -lt 200 ]; do echo line $i; i=$((i+1)); done; sleep 0.5; echo la''ter\n"); wait_text("line 199");
    draw(); one->follow = 0; one->y_at = 500;
    key(AKEYCODE_TAB, AMETA_CTRL_ON); CHECK(front == tabs[1] && !one->news, "ctrl tab");
    float row = (float)(one->y_from * ch) + one->y_at;
    for (int i = 0; i < 100 && !has_text(one, "later"); i++) turn(20);
    CHECK(has_text(one, "later") && one->news, "it does not go on, or nothing tells");
    CHECK((float)(one->y_from * ch) + one->y_at == row, "what was looked at there moves");
    draw(); shot("tabs"); fake.dark = 0; shot("tabs-light"); fake.dark = 1;
    key(AKEYCODE_TAB, AMETA_CTRL_ON | AMETA_SHIFT_ON); CHECK(front == one && !one->news && !one->follow, "ctrl shift tab");
    type_in("echo ty''ped\n"); CHECK(wait_text("typed") && !has_text(tabs[1], "typed") && one->follow, "typing after it");
    /* a turned phone, and larger text: all of them hear of it */
    size(2400, 1080, 60, 40, 0, 0); rest(); CHECK(one->term.cols == tabs[1]->term.cols && one->term.cols > 80, "a turn does not reach both: %d, %d", one->term.cols, tabs[1]->term.cols);
    shot("tabs-wide"); upright(); rest();
    /* closed: at once, or when a program runs only the second time */
    tap_on("SHELL 2"); int said_so = toasts;
    tap_on("CLOSE SHELL"); CHECK(ntabs == 2 && toasts == said_so + 1, "a running program ends without a word");
    tap_on("SHELL 1"); tap_on("SHELL 2"); tap_on("CLOSE SHELL"); CHECK(ntabs == 2, "the first press counts for ever");
    tap_on("CLOSE SHELL"); CHECK(ntabs == 1 && front == one && one->sh && watching() == 1, "the second press does not close it: %d", ntabs);
    rest(); CHECK(!drawn("SHELL 1") && one->term.rows == rows, "one shell, and still a row of tabs");
    /* as many as there may be; those that end by themselves go, in front or not */
    for (int i = 0; i < MOST_TABS + 2; i++) { key(AKEYCODE_T, AMETA_CTRL_ON | AMETA_SHIFT_ON); settle(); }
    CHECK(ntabs == MOST_TABS && watching() == MOST_TABS, "%d tabs", ntabs); rest(); shot("tabs-most");
    next_tab(1); CHECK(front == one, "after the last comes the first");
    show_tab(tabs[3]); tab *four = front; type_in("sleep 0.3; exit 5\n"); show_tab(tabs[5]);
    tab *six = front;
    for (int i = 0; i < 100 && ntabs == MOST_TABS; i++) turn(20);
    CHECK(ntabs == MOST_TABS - 1 && front == six && tabs[3] != four, "one that ended behind is still there");
    type_in("exit\n"); for (int i = 0; i < 100 && ntabs == MOST_TABS - 1; i++) turn(20);
    CHECK(ntabs == MOST_TABS - 2 && front == tabs[4] && front->sh && !drawn("SHELL 7"), "one that ended in front: %d", ntabs);
    static const int sizes[][2] = { { 1080, 2400 }, { 2400, 1080 }, { 1700, 1000 }, { 2200, 2000 } };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++)
        for (int k = 0; k < ntabs; k++) { size(sizes[i][0], sizes[i][1], 60, 40, 0, 0); rest(); show_tab(tabs[k]); draw(); }
    upright(); rest();
    while (ntabs > 1) { settle(); key(AKEYCODE_W, AMETA_CTRL_ON | AMETA_SHIFT_ON); }
    key(AKEYCODE_W, AMETA_CTRL_ON | AMETA_SHIFT_ON); CHECK(ntabs == 1 && front->sh, "the last one can be closed");
    for (int i = 0; i < 10; i++) turn(20);
    shell_stop(front->sh); front->sh = NULL; for (int i = 0; i < 10; i++) turn(20); CHECK(!front->over && !watching(), "a stopped shell is told of");
}

static void test_app(const char *home)
{
    static ANativeActivity act;
    act.internalDataPath = home;
    fake.activity = &act;
    fake.dark = 1;
    upright();
    app_init(&fake);
    draw();
    NEED(ntabs && front->sh, "no shell runs");
    type_in("PS1='$ '; echo $((6*7))-$TERM-$HOME\n");
    char want[300];
    snprintf(want, sizeof want, "42-xterm-256color-%s", home);
    NEED(wait_text(want), "the shell does not do what is typed");
    CHECK(!*nothing && !field.cur, "the keyboard's text stays");
    type_in("stty size; tty\n"); snprintf(want, sizeof want, "%d %d", front->term.rows, front->term.cols);
    CHECK(wait_text(want), "the shell does not know the size, %s", want);
    CHECK(wait_text("/dev/pts/"), "the shell is on no terminal");
    /* tap: the keyboard, and the shell hears of the new size */
    int rows = front->term.rows;
    tap(300, 700); CHECK(keyboard_shown, "a tap does not show the keyboard");
    rest(); CHECK(front->term.rows < rows, "the keyboard hides rows"); rows = front->term.rows;
    type_in("clear; stty size\n"); snprintf(want, sizeof want, "%d %d", front->term.rows, front->term.cols); CHECK(wait_text(want), "the shell was not told of %s", want);
    shot("keyboard");
    capk_keyboard(&fake, 0, NULL); rest(); CHECK(front->term.rows > rows, "the rows do not come back");
    /* CTRL and the next key, from the keyboard and from the row of keys */
    type_in("cat\n"); type_in("catted\n"); wait_text("catted\ncatted");
    tap_on("CTRL"); CHECK(held == VT_CTRL, "CTRL is not held"); type_in("c"); CHECK(!held, "CTRL stays held");
    type_in("echo st''atus $?\n"); CHECK(wait_text("status 130"), "ctrl c does not stop cat");
    type_in("echo aXb"); key(AKEYCODE_DEL, 0); key(AKEYCODE_A, 0); type_in("\n"); CHECK(wait_text("\naXa"), "backspace and a hardware key");
    type_in("echo a"); tap_on("|"); type_in("tr a "); tap_on("-"); type_in("; echo\n"); CHECK(wait_text("\n-\n"), "| and - do not type");
    /* the history is looked back at, and stays put while more comes */
    type_in("i=0; while [ $i -lt 300 ]; do echo row $i; i=$((i+1)); done; echo la''st\n"); NEED(wait_text("last"), "300 rows");
    draw();
    CHECK(front->follow && front->y_at == (float)most(), "the view is not at the end");
    touch(AMOTION_EVENT_ACTION_DOWN, 500, 900);
    for (int i = 1; i <= 20; i++) touch(AMOTION_EVENT_ACTION_MOVE, 500, (float)(900 + i * 40));
    usleep(100000);
    touch(AMOTION_EVENT_ACTION_UP, 500, 1700); draw();
    float looked = front->y_at;
    CHECK(!front->follow && front->y_at < (float)most() - 500, "a drag does not look back: %g of %d", (double)front->y_at, most());
    type_in(""); say("\r\nmore\r\n"); draw(); CHECK(front->y_at == looked, "the view moves with what comes");
    shot("back");
    type_in("\n"); draw(); CHECK(front->follow && front->y_at == (float)most(), "typing does not show the end");
    /* a word picked, its end moved, copied; pasted */
    type_in("clear; echo hello-there world\n"); wait_text("\nhello-there world"); for (int i = 0; i < 5; i++) turn(20);
    draw();
    int row = 0;
    while (row < front->term.rows && (vt_row(&front->term, row)[0].ch & VT_CHAR) != 'h') row++;
    float wx = (float)(view_box(&fake).x + 3 * cw + 2), wy = (float)(row_y(front->term.total + row) + ch / 2);
    touch(AMOTION_EVENT_ACTION_DOWN, wx, wy); fire(&long_press); touch(AMOTION_EVENT_ACTION_UP, wx, wy);
    CHECK(picked && buzzes, "a long press picks nothing"); shot("picked");
    capk_box v_ = view_box(&fake);
    float hx = (float)(v_.x + 11 * cw), hy = wy + (float)ch;
    touch(AMOTION_EVENT_ACTION_DOWN, hx, hy); touch(AMOTION_EVENT_ACTION_MOVE, hx + (float)(3 * cw), hy); touch(AMOTION_EVENT_ACTION_MOVE, hx + (float)(6 * cw), hy); touch(AMOTION_EVENT_ACTION_UP, hx + (float)(6 * cw), hy);
    tap_on("COPY"); CHECK(!strcmp(clip, "hello-there world"), "copied: \"%s\"", clip); CHECK(!picked, "it stays picked");
    strcpy(clip, "echo pas''ted"); touch(AMOTION_EVENT_ACTION_DOWN, wx, wy); fire(&long_press); touch(AMOTION_EVENT_ACTION_UP, wx, wy); tap_on("PASTE"); type_in("\n"); CHECK(wait_text("\npasted"), "PASTE");
    /* the size of the text */
    float dp = kept.dp; int cols = front->term.cols;
    tap_on("A+"); rest(); CHECK(kept.dp == dp + 1 && saves == 1 && front->term.cols < cols, "A+: %g, %d saves", (double)kept.dp, saves); tap_on("A-"); rest(); CHECK(front->term.cols == cols, "A-");
    fingers = 1; touch(AMOTION_EVENT_ACTION_DOWN, 400, 800); fingers = 2; second.x = 700; second.y = 800; /* phone.h's getY has both at one height */
    touch(AMOTION_EVENT_ACTION_POINTER_DOWN, 400, 800); second.x = 1000; touch(AMOTION_EVENT_ACTION_MOVE, 400, 800); touch(AMOTION_EVENT_ACTION_POINTER_UP, 400, 800); fingers = 1; touch(AMOTION_EVENT_ACTION_UP, 400, 800);
    CHECK(kept.dp == dp * 2, "two fingers: %g", (double)kept.dp); shot("large"); set_size(dp); rest();
    /* a program with a screen of its own: a drag is arrows, or the wheel */
    type_in("clear; printf '\\033[?1049h'; cat -v\n"); for (int i = 0; i < 20 && !front->term.alt; i++) turn(50);
    CHECK(front->term.alt, "no alternate screen"); draw();
    touch(AMOTION_EVENT_ACTION_DOWN, 500, 900); touch(AMOTION_EVENT_ACTION_MOVE, 500, 900 - 2.5f * (float)ch); touch(AMOTION_EVENT_ACTION_UP, 500, 900 - 2.5f * (float)ch);
    CHECK(wait_text("^[[B^[[B"), "a drag is not two arrows"); say("\033[?1000h\033[?1006h"); tap(500, 900); CHECK(wait_text("^[[<0;"), "a tap is no click");
    tap_on("CTRL"); type_in("c"); type_in("printf '\\033[?1049l\\033[?1000l'\n"); for (int i = 0; i < 40 && (front->term.alt || front->term.mouse); i++) turn(50);
    CHECK(!front->term.alt && !front->term.mouse, "the main screen does not come back");
    /* a paste that the shell is slow to read */
    type_in("stty -echo; clear; sleep 1; wc -c\n"); for (int i = 0; i < 5; i++) turn(50);
    static char big[60001];
    for (int i = 0; i < 60000; i++) big[i] = i % 60 == 59 ? '\r' : 'x';
    type(big, 60000); type("\004", 1); CHECK(wait_text("60000"), "a long paste is cut"); type_in("stty echo\n");
    /* a picture of all it can do */
    capk_keyboard(&fake, 0, NULL); rest();
    type_in("clear\n"); for (int i = 0; i < 10; i++) turn(20);
    say("\033[H\033[2J");
    for (int i = 0; i < 16; i++) { char s[80]; snprintf(s, sizeof s, "\033[%dm%2d\033[0m \033[%d;30m%2d\033[0m%s", i < 8 ? 30 + i : 82 + i, i, i < 8 ? 40 + i : 92 + i, i, i % 4 == 3 ? "\r\n" : "  "); say(s); }
    say("\033[1mbold\033[0m \033[2mdim\033[0m \033[3mitalic\033[0m \033[4munder\033[0m \033[7minverse\033[0m \033[9mstruck\033[0m \033[8mhidden\033[0m\r\n");
    for (int i = 0; i < 4; i++) { char s[600]; int n = 0; for (int j = 0; j < 36; j++) n += sprintf(s + n, "\033[48;5;%dm ", 16 + i * 36 + j); sprintf(s + n, "\033[0m\r\n"); say(s); }
    say("\u250c\u2500\u252c\u2500\u2510 \u2554\u2550\u2566\u2550\u2557 \u250f\u2501\u2533\u2501\u2513 \u256d\u2500\u256e \u2588\u2587\u2586\u2585\u2584\u2583\u2582\u2581\r\n"
        "\u2502 \u2502 \u2502 \u2551 \u2551 \u2551 \u2503 \u2503 \u2503 \u2502 \u2502 \u2588\u2589\u258a\u258b\u258c\u258d\u258e\u258f\r\n"
        "\u251c\u2500\u253c\u2500\u2524 \u2560\u2550\u256c\u2550\u2563 \u2523\u2501\u254b\u2501\u252b \u2570\u2500\u256f \u2591\u2592\u2593\u2588 \u2596\u2597\u2598\u2599\u259a\u259b\u259c\u259d\u259e\u259f\r\n"
        "\u2514\u2500\u2534\u2500\u2518 \u255a\u2550\u2569\u2550\u255d \u2517\u2501\u253b\u2501\u251b \u255e\u2561\u2565\u256b \u28ff\u28f6\u28e4\u28c0\r\n"
        "caf\u00e9 \u0416\u0438 \u03b1\u03b2 \u20ac \u2192 \u2713 \u65e5\u672c|\r\n");
    shot("all"); fake.dark = 0; shot("all-light"); fake.dark = 1;
    /* every size of screen: the buttons fit, and a turn is no trouble */
    static const int sizes[][2] = { { 1080, 2400 }, { 2400, 1080 }, { 840, 1700 }, { 1700, 840 }, { 2200, 2000 } };
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++)
        for (int kb = 0; kb < 2; kb++) {
            size(sizes[i][0], sizes[i][1], 60, 40, 0, 0);
            fake.keyboard_height = kb ? sizes[i][1] / 2 : 0; rest(); picked = 1; draw(); picked = 0;
        }
    fake.keyboard_height = 0; size(2400, 1080, 60, 40, 100, 0); rest(); shot("wide"); upright(); rest();
    /* the end of the shell, and another */
    type_in("exit 3\n"); CHECK(wait_text("has ended (3)"), "the end is not told"); CHECK(front->over && !front->sh, "it still runs"); shot("ended");
    type_in("x"); CHECK(!front->over && front->sh, "a key starts no other"); type_in("echo ag''ain\n"); CHECK(wait_text("again"), "the second shell does nothing");
    test_away();
    test_tabs(home);
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    test_text(); test_moves(); test_looks(); test_answers(); test_keys(); test_resize(); test_noise();
    vt_free(&v);
    char home[512];
    if (chdir(argv[1]) || !getcwd(home, sizeof home)) { perror(argv[1]); return 1; }
    test_app(home);
    if (front) vt_free(&front->term);
    free(front);
    if (!fails) printf("ok   term: %d checks\n", checks);
    return fails != 0;
}
