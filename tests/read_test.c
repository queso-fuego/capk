/* The whole of apps/read on the host: its screens, lists, views and threads, with the runtime's
 * drawing, fonts and pdf.c, on a screen in memory. What is Android's is faked here: touches, the
 * looper, the activity, image decoding, and PdfRenderer, whose pages show their number. Built with
 * ASan and UBSan, and again with TSan for the threads.
 *   read_test DIR SERIF BOLD ITALIC BOTH SANS BOLD ITALIC BOTH MONO
 * DIR gets the books, the app's data, and a picture of each screen looked at. */
#define TEST "read"
#include "check.h"
#include "books.h"
#include "../apps/read/main.c"
#include "../apps/read/paragraphs.h"
#include "../tools/png.h"
#include <android/font_matcher.h>
#include <jni.h>
#include <poll.h>
#include <stdarg.h>

static char dir[400];                           /* DIR */
static char logged[1 << 16];                    /* the log since forget() */
static size_t nlogged;
int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    static char lock;                           /* the threads log too */
    char s[2048];
    va_list ap;
    (void)tag;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    while (__atomic_test_and_set(&lock, __ATOMIC_ACQUIRE)) ;
    if (nlogged + (size_t)n + 2 < sizeof logged) { memcpy(logged + nlogged, s, (size_t)n); nlogged += (size_t)n; logged[nlogged++] = '\n'; }
    __atomic_clear(&lock, __ATOMIC_RELEASE);
    if (getenv("VERBOSE")) fprintf(stderr, "%c %s\n", prio >= ANDROID_LOG_ERROR ? 'E' : ' ', s);
    return 0;
}

/* ---- the system's fonts */
static char *font_file[9];
struct AFont { const char *path; };
struct AFontMatcher { int bold, italic; };
static struct AFont the_font;
static struct AFontMatcher the_matcher;
AFontMatcher *AFontMatcher_create(void) { return &the_matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setLocales(AFontMatcher *m, const char *tags) { (void)m; (void)tags; }
int __system_property_get(const char *name, char *value) { (void)name; *value = 0; return 0; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { m->bold = w > 500; m->italic = i; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text,
                          const uint32_t n, uint32_t *run)
{
    (void)text; (void)n; (void)run;
    the_font.path = font_file[!strcmp(family, "monospace") ? 8 : (!strcmp(family, "serif") ? 0 : 4) + m->bold + 2 * m->italic];
    return &the_font;
}
uint16_t AFont_getWeight(const AFont *f) { (void)f; return the_matcher.bold ? 700 : 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return the_matcher.italic; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { return f->path; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

/* ---- the looper: what the app and pdf.c watch, polled by run() */
static struct { int fd; ALooper_callbackFunc fn; void *data; } watched[16];
static int nwatched;
ALooper *ALooper_forThread(void) { return NULL; }
int ALooper_addFd(ALooper *l, int fd, int ident, int events, ALooper_callbackFunc fn, void *data)
{
    (void)l; (void)ident; (void)events;
    watched[nwatched].fd = fd;
    watched[nwatched].data = data;
    watched[nwatched++].fn = fn;
    return 1;
}
int ALooper_removeFd(ALooper *l, int fd) { (void)l; (void)fd; return 1; }       /* no timer is freed here */

/* ---- the activity and the runtime's other helpers */
static ANativeActivity activity;
static capk_app the_app;
static int want_redraw, all_files = 1, given_fd = -1;
static char given_name[64], opened_url[256], toast[256];
static void (*life)(int);
static void *keep_at;
static size_t keep_size;
static char keep_copy[8192];
static int restoring;
static capk_edit *keyboard_on;
static char clipboard[256];

void capk_redraw(capk_app *a) { (void)a; want_redraw = 1; }
void capk_animate(capk_app *a, int on) { a->animating = on; want_redraw |= on; }
void capk_set_theme(capk_app *a, int t) { a->theme = t % 3; a->dark = a->theme == CAPK_DARK; want_redraw = 1; }
void capk_toast(capk_app *a, const char *s) { (void)a; snprintf(toast, sizeof toast, "%s", s); }
int  capk_open_url(capk_app *a, const char *u) { (void)a; snprintf(opened_url, sizeof opened_url, "%s", u); return 0; }
int  capk_all_files(capk_app *a, int ask) { (void)a; if (ask) all_files = 1; return all_files; }
int  capk_key_char(capk_app *a, const AInputEvent *e) { (void)a; (void)e; return 0; }
void capk_on_lifecycle(void (*fn)(int)) { life = fn; }
void capk_keyboard(capk_app *a, int show, capk_edit *e)
{
    a->keyboard_up = show;
    a->keyboard_height = show ? a->height * 2 / 5 : 0;
    keyboard_on = show ? e : NULL;
}
static void type(const char *s)                 /* at the cursor */
{
    int len, cur, sel, k = (int)strlen(s);
    if (!keyboard_on) return;
    capk__edit_text(keyboard_on, &len, &cur, &sel);
    capk__edit_typed(&the_app, keyboard_on, cur < sel ? cur : sel, cur > sel ? cur : sel, s, cur + k, cur + k);
}
int capk_clipboard_set(capk_app *a, const char *s) { (void)a; snprintf(clipboard, sizeof clipboard, "%s", s); return 0; }
char *capk_clipboard_get(capk_app *a) { (void)a; return strdup(clipboard); }
int capk_keep(capk_app *a, void *state, size_t size)
{
    (void)a;
    keep_at = state;
    keep_size = size;
    if (restoring) memcpy(state, keep_copy, size);
    return restoring;
}
int capk_opened_file(capk_app *a, char *name, size_t size)
{
    int fd = given_fd;
    (void)a;
    given_fd = -1;
    snprintf(name, size, "%s", given_name);
    return fd;
}
static void data_path(const char *name, char *path, size_t n) { snprintf(path, n, "%s/data/%s", dir, name); }
void *capk_load(capk_app *a, const char *name, size_t *size)
{
    char path[500];
    (void)a;
    data_path(name, path, sizeof path);
    FILE *f = fopen(path, "rb");
    char *d = f ? calloc(1, 1 << 20) : NULL;
    if (d) *size = fread(d, 1, (1 << 20) - 1, f);
    if (f) fclose(f);
    return d;
}
int capk_save(capk_app *a, const char *name, const void *d, size_t n)
{
    char path[500];
    (void)a;
    data_path(name, path, sizeof path);
    write_file(path, d, n);
    return 0;
}
int capk_image_decode(const void *d, size_t n, int w, int h, capk_canvas *img)       /* any picture is a sunset */
{
    int iw, ih;
    if (!picture_size(d, n, &iw, &ih)) return -1;
    *img = (capk_canvas){ malloc((size_t)w * (size_t)h * 4), w, h, w };
    for (int i = 0; i < w * h; i++) img->px[i] = RGB(240, 150 - i / w * 100 / h, 60 + i / w * 120 / h);
    return 0;
}
void capk_image_free(capk_canvas *img) { free(img->px); img->px = NULL; }

/* ---- PdfRenderer: 40 pages, the third in landscape; "needle" is on pages 2 and 5 */
struct capk__pdf { capk_font *font; int draws; };
static int pdf_open_now, pdf_draws;
int capk__java_ready(capk_app *a) { (void)a; return 0; }
capk__pdf *capk__pdf_open(int fd, int *pages, char *err, size_t n)
{
    char head[5] = "";
    if (read(fd, head, 4) != 4 || strcmp(head, "%PDF")) { snprintf(err, n, "not a PDF, or a damaged one"); close(fd); return NULL; }
    close(fd);
    capk__pdf *p = calloc(1, sizeof *p);
    p->font = capk_font_file(font_file[4], 0);
    *pages = 40;
    __atomic_add_fetch(&pdf_open_now, 1, __ATOMIC_ACQ_REL);
    return p;
}
int capk__pdf_size(capk__pdf *p, int page, float *w, float *h)
{
    (void)p;
    *w = page == 2 ? 792 : 612;
    *h = page == 2 ? 612 : 792;
    return 0;
}
int capk__pdf_draw(capk__pdf *p, const capk_pdf_view *v, uint32_t *px)
{
    capk_canvas c = { px, v->w, v->h, v->w };
    char s[8];
    __atomic_add_fetch(&pdf_draws, 1, __ATOMIC_ACQ_REL);
    capk_clear(&c, RGB(255, 255, 255));
    if (v->page == 6) return -1;                /* a page that is damaged */
    snprintf(s, sizeof s, "%d", v->page + 1);
    int em = v->pw / 3 < 1000 ? v->pw / 3 : 1000;
    capk_rect(&c, -v->x, -v->y, v->pw, v->ph / 20, RGB(30, 80, 180));
    capk_font_text(&c, p->font, v->pw / 3 - v->x, v->ph / 4 - v->y, em, RGB(20, 20, 20), s);
    for (int i = 0; i < 12; i++)
        capk_rect(&c, v->pw / 10 - v->x, v->ph * (60 + 3 * i) / 100 - v->y, v->pw * 8 / 10, v->ph / 120, RGB(120, 120, 120));
    usleep(3000);
    return 0;
}
int capk__pdf_find(capk__pdf *p, int page, const char *text, capk_pdf_box **box)
{
    (void)p;
    if ((page != 1 && page != 4) || strcasecmp(text, "needle")) return 0;
    *box = malloc(2 * sizeof **box);
    (*box)[0] = (capk_pdf_box){ 61, 475, 200, 490 };
    (*box)[1] = (capk_pdf_box){ 300, 570, 400, 585 };
    return 2;
}
/* page 1 as Android gives a page of two columns; page 3 is a scan; the others have their number, and
   page 2 more lines than boxes */
static int pdf_texts;
char *capk__pdf_text(capk__pdf *p, int page, capk_pdf_box **box, int *n)
{
    static const capk_pdf_box first[] = { { 34, 37, 323, 62 }, { 34, 122, 291, 135 }, { 34, 137, 292, 149 }, { 34, 151, 120, 162 },
                                          { 34, 178, 291, 191 }, { 34, 192, 160, 205 }, { 320, 122, 578, 135 }, { 320, 137, 400, 149 } };
    char s[300];
    (void)p;
    *box = NULL;
    *n = 0;
    __atomic_add_fetch(&pdf_texts, 1, __ATOMIC_ACQ_REL);
    if (page == 2) return NULL;
    if (page == 0) snprintf(s, sizeof s, "The keeper\r\nIt was a bright cold day in the harbour,\r\nand the gulls had been up since before\r\nanybody else.\r\n"
                            "The keeper walked slowly along the well-\r\nknown wall.\r\nRight of it was the sea, wide and grey as\r\nstone.\r\n");
    else snprintf(s, sizeof s, "Page number %d\r\n%s", page + 1, page == 1 ? "and more\r\n" : "");
    *n = page ? 1 : 8;
    *box = malloc((size_t)*n * sizeof **box);
    memcpy(*box, first, (size_t)*n * sizeof **box);
    return strdup(s);
}
void capk__pdf_close(capk__pdf *p)
{
    capk_font_free(p->font);
    free(p);
    __atomic_sub_fetch(&pdf_open_now, 1, __ATOMIC_ACQ_REL);
}

/* ---- events */
struct AInputEvent { int type, action, key, n; float x[2], y[2]; int64_t t; };
int32_t AInputEvent_getType(const AInputEvent *e) { return e->type; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { return e->action; }
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { return e->t; }
size_t AMotionEvent_getPointerCount(const AInputEvent *e) { return (size_t)e->n; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { return e->x[i]; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { return e->y[i]; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }
int32_t AKeyEvent_getMetaState(const AInputEvent *e) { (void)e; return 0; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *e) { return e->key; }
int32_t AKeyEvent_getAction(const AInputEvent *e) { return e->action; }

static capk_canvas screen;
static void frame(void)
{
    want_redraw = 0;
    the_app.dt = 1 / 60.0f;
    capk__ui_frame();
    if (capk__access) capk__access->begin(&screen);
    app_draw(&the_app, &screen);
    if (capk__access) capk__access->end(&the_app, &screen);
}
/* what comes in and the drawing it asks for, for at least ms, and until all is quiet */
static void pump(int ms)
{
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int quiet = 0; ; ) {
        struct pollfd p[16];
        for (int i = 0; i < nwatched; i++) p[i] = (struct pollfd){ watched[i].fd, POLLIN, 0 };
        int got = poll(p, (nfds_t)nwatched, the_app.animating || want_redraw ? 0 : 10);
        for (int i = 0; got > 0 && i < nwatched; i++) if (p[i].revents) watched[i].fn(watched[i].fd, 1, watched[i].data);
        int drew = want_redraw || the_app.animating;
        if (drew) frame();
        quiet = got > 0 || drew ? 0 : quiet + 1;
        clock_gettime(CLOCK_MONOTONIC, &t);
        long past = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
        if ((past >= ms && quiet >= 4) || past > 20000) break;
    }
}

static int64_t event_time = 1000000000;
static void event(int action, float x, float y, int n, float x2, float y2)
{
    AInputEvent e = { AINPUT_EVENT_TYPE_MOTION, action, 0, n, { x, x2 }, { y, y2 }, event_time += 10000000 };
    app_input(&the_app, &e);
}
static void tap(float x, float y)
{
    event(AMOTION_EVENT_ACTION_DOWN, x, y, 1, 0, 0);
    event(AMOTION_EVENT_ACTION_UP, x, y, 1, 0, 0);
}
static void drag(float x0, float y0, float x1, float y1, int hold)     /* hold: no fling at its end */
{
    event(AMOTION_EVENT_ACTION_DOWN, x0, y0, 1, 0, 0);
    for (int i = 1; i <= 10; i++) {
        event(AMOTION_EVENT_ACTION_MOVE, x0 + (x1 - x0) * (float)i / 10, y0 + (y1 - y0) * (float)i / 10, 1, 0, 0);
        frame();
    }
    if (hold) event_time += 200000000;
    event(AMOTION_EVENT_ACTION_UP, x1, y1, 1, 0, 0);
}
static void pinch(float by)
{
    float x = (float)the_app.width / 2, y = (float)the_app.height / 2, d = 150;
    event(AMOTION_EVENT_ACTION_DOWN, x - d, y, 1, 0, 0);
    event(AMOTION_EVENT_ACTION_POINTER_DOWN | 1 << 8, x - d, y, 2, x + d, y);
    for (int i = 1; i <= 10; i++) {
        float s = d * (1 + (by - 1) * (float)i / 10);
        event(AMOTION_EVENT_ACTION_MOVE, x - s, y, 2, x + s, y);
        frame();
    }
    event(AMOTION_EVENT_ACTION_POINTER_UP | 1 << 8, x - d * by, y, 2, x + d * by, y);
    event(AMOTION_EVENT_ACTION_UP, x - d * by, y, 1, 0, 0);
}
static void press_key(int code)
{
    AInputEvent e = { AINPUT_EVENT_TYPE_KEY, AKEY_EVENT_ACTION_DOWN, code, 0, { 0 }, { 0 }, 0 };
    app_input(&the_app, &e);
    e.action = AKEY_EVENT_ACTION_UP;
    app_input(&the_app, &e);
}

static int find_button(const char *label, capk_box *b)         /* one whose label starts so */
{
    const char *s;
    frame();
    for (int i = 0; capk__ui_drawn(i, b, &s); i++) if (!strncmp(s, label, strlen(label)) && b->h > 0) return 1;
    return 0;
}
static int press(const char *label)
{
    capk_box b;
    if (!find_button(label, &b)) return 0;
    tap((float)(b.x + b.w / 2), (float)(b.y + b.h / 2));
    pump(0);
    return 1;
}
static int has(const char *label) { capk_box b; return find_button(label, &b); }
static void middle(void) { tap((float)the_app.width / 2, (float)the_app.height / 2); pump(350); }      /* past a double tap */
/* a picture of the screen, but for the TSan run: the other one writes the same, far faster */
static void shot(const char *name)
{
    char path[500];
    pump(0);
    frame();
#ifdef __SANITIZE_THREAD__
    return;
#endif
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    if (png_write(path, screen.px, screen.w, screen.h, screen.stride, 0)) perror(path);
}
static void size_screen(int w, int h)
{
    free(screen.px);
    screen = (capk_canvas){ calloc((size_t)w * (size_t)h, 4), w, h, w };
    the_app.width = w;
    the_app.height = h;
    the_app.safe_top = w < h ? 100 : 40;
    the_app.safe_bottom = 60;
    the_app.safe_left = w < h ? 0 : 100;
    the_app.safe_right = 0;
    want_redraw = 1;
}

/* as Android does: the activity is made and shown; its state comes back if restore is set */
static void launch(int restore)
{
    if (life) life(0);
    if (keep_at) memcpy(keep_copy, keep_at, keep_size);
    restoring = restore;
    the_app.keyboard_up = the_app.keyboard_height = the_app.animating = 0;
    app_init(&the_app);
    restoring = 0;
    life(1);
    pump(0);
}

static void check_epub(void)
{
    char url[300];
    CHECK(press("The capk Reader & Co."), "the EPUB is not listed by its title");
    CHECK(in_book() && reads_epub() && epubview_place().a == 0, "it does not open");
    shot("epub");
    place first = epubview_place();
    tap((float)the_app.width * 0.9f, 2150); pump(0);
    CHECK(place_before(first, epubview_place()), "a tap at the right does not turn the page");
    tap((float)the_app.width * 0.1f, 2150); pump(0);
    CHECK(!memcmp(&first, (place[]){ epubview_place() }, sizeof first), "nor one at the left turn it back");
    event(AMOTION_EVENT_ACTION_DOWN, 900, 1200, 1, 0, 0);
    for (int i = 1; i < 8; i++) event(AMOTION_EVENT_ACTION_MOVE, 900 - 60 * (float)i, 1200, 1, 0, 0);
    shot("epub-swipe");
    event(AMOTION_EVENT_ACTION_UP, 440, 1200, 1, 0, 0); pump(0);
    CHECK(place_before(first, epubview_place()), "a swipe does not turn the page");
    for (int i = 0; i < 40 && epubview_place().a == 0; i++) { press_key(AKEYCODE_DPAD_RIGHT); pump(0); }
    int pages;
    CHECK(epubview_place().a == 1 && epubview_page(&pages) == 0 && pages > 5, "the next chapter does not follow");
    press_key(AKEYCODE_DPAD_LEFT); pump(0);
    int at = epubview_page(&pages);
    CHECK(epubview_place().a == 0 && at == pages - 1, "back from it is page %d of %d, not the last", at, pages);

    middle();
    CHECK(has("LIBRARY") && has("CONTENTS") && has("SETTINGS") && has("SEARCH") && has("MARK"), "a tap in the middle shows no bars");
    shot("epub-bars");
    CHECK(press("CONTENTS") && has("A part of two"), "no contents");
    shot("epub-contents");
    CHECK(press("A part of two") && epubview_place().a == 1 && epubview_contents() == 2, "a chapter does not open from the contents");
    pump(0);
    at = epubview_page(&pages);
    CHECK(at > 3, "a part within a chapter opens on page %d", at);

    middle();
    CHECK(press("MARK") && now->nmarks == 1 && has("MARKED"), "MARK does not mark");
    place marked = epubview_place();
    middle();
    press_key(AKEYCODE_DPAD_RIGHT); pump(0);
    middle();
    CHECK(has("MARK") && !has("MARKED"), "the next page is marked too");
    CHECK(press("CONTENTS") && press("BOOKMARKS"), "no bookmarks");
    shot("epub-marks");
    CHECK(press("") && !memcmp(&marked, (place[]){ epubview_place() }, sizeof marked), "a bookmark does not open");

    /* the place stays when the text's size, the margins or the screen change */
    int len;
    doc *d = epub_chapter(epubview_book(), 1);
    int word = capk_find(d->text, 0, "xylophone", &len);
    doc_free(d);
    middle();
    CHECK(press("SEARCH") && the_app.keyboard_up && keyboard_on, "SEARCH brings no keyboard");
    type("xylophones");
    press_key(AKEYCODE_DEL);
    CHECK(!strcmp(query, "xylophone"), "it has \"%s\"", query);
    shot("epub-type");
    CHECK(press("FIND"), "no FIND");
    pump(200);
    const hit *h;
    int n = epubview_hits(&h);
    CHECK(n == 2 && !epubview_searching() && h[0].at.a == 1 && h[1].at.a == 2, "%d found, not 2 in order", n);
    shot("epub-found");
    tap(500, (float)(view(&the_app).y + 20)); pump(0);
    place found = { 1, word };
    CHECK(epubview_shows(found), "what was found is not on the page");
    shot("epub-marked");
    middle();
    CHECK(press("SETTINGS") && has("SERIF") && has("SEPIA"), "no settings");
    for (int i = 0; i < 9; i++) press("+");
    CHECK(look_of.size == 27 && epubview_shows(found), "bigger text loses the place");
    CHECK(press("SEPIA") && press("WIDE") && epubview_shows(found), "wide margins lose the place");
    shot("epub-look");
    CHECK(press("SANS") && press("DARK") && epubview_shows(found), "another font loses the place");
    middle();
    shot("epub-dark");
    size_screen(2400, 1080); pump(0);
    CHECK(epubview_shows(found), "turning the phone loses the place");
    shot("epub-wide");
    size_screen(1080, 2400); pump(0);
    CHECK(epubview_shows(found), "and turning it back");
    launch(1);
    CHECK(in_book() && epubview_shows(found) && now->nmarks == 1, "a restart loses the place");
    middle();
    press("SETTINGS");
    for (int i = 0; i < 9; i++) press("-");
    press("MEDIUM"); press("SERIF"); press("AUTO");
    middle();

    /* links: a note and back, and the web's */
    epubview_go((place){ 0, 0 }, 0);
    pump(0);
    const laid *t = NULL;
    look l = { &serif, text_box(&the_app).w, text_box(&the_app).h, capk_dp(&the_app, 18), the_app.dpi };
    laid *own = lay_out(epubview_book(), 0, &l);
    t = own;
    for (int link = 0; t && link < 2; link++)
        for (int pg = 0, done = 0; pg < t->npg && !done; pg++)
            for (int i = t->pg[pg].line; i < t->pg[pg].line + t->pg[pg].n && !done; i++)
                for (int k = t->ln[i].piece; k < t->ln[i].piece + t->ln[i].n && !done; k++) {
                    if (t->pc[k].link != link) continue;
                    capk_box b = text_box(&the_app);
                    place from = { 0, t->pg[pg].from };
                    done = 1;
                    epubview_go(from, 0);
                    pump(0);
                    tap((float)(b.x + t->pc[k].x + 5), (float)(b.y + t->ln[i].y + t->ln[i].h / 2));
                    pump(0);
                    if (link) continue;
                    CHECK(epubview_place().a == 2, "the note's link does not open it");
                    press_key(AKEYCODE_BACK); pump(0);
                    CHECK(!memcmp(&from, (place[]){ epubview_place() }, sizeof from), "BACK does not come back from a link");
                }
    laid_free(own);
    snprintf(url, sizeof url, "%s", opened_url);
    CHECK(!strcmp(url, "https://example.org/"), "the web link opens \"%s\"", url);

    middle();                                                   /* the slider */
    capk_box s = slider_box(&the_app);
    drag((float)s.x, (float)(s.y + s.h / 2), (float)(s.x + track_w(&the_app)), (float)(s.y + s.h / 2), 1);
    pump(0);
    CHECK(epubview_place().a == 2 && epubview_permille() == 1000, "the slider's end is chapter %d, %d", epubview_place().a, epubview_permille());
    press_key(AKEYCODE_DPAD_RIGHT); pump(0);
    CHECK(epubview_place().a == 2, "there is a page after the last");
    CHECK(press("LIBRARY") && !in_book() && now == NULL, "LIBRARY does not close the book");
    CHECK(count() > 0 && !books[0]->pdf && books[0]->permille == 1000, "the library does not know how far it was read");
    shot("library");
}

/* ---- a screen reader. The part of jni.c that talks to Android is not here */
void capk__access_ring(int *id, uint32_t *color, int *thick) { *id = 0; *color = 0; *thick = 1; }
void capk__access_changed(capk_app *a, int changed) { (void)a; (void)changed; }
void capk__access_typed(const capk__node *n, const char *old) { (void)n; (void)old; }
jobject capk__access_provider(JNIEnv *env, jobject v) { (void)env; (void)v; return NULL; }
jobject capk__access_info(JNIEnv *env, int id) { (void)env; (void)id; return NULL; }
jobject capk__access_focus(JNIEnv *env, int w) { (void)env; (void)w; return NULL; }
int capk__access_do(JNIEnv *env, int id, int action, jobject args) { (void)env; (void)id; (void)action; (void)args; return 0; }

/* the next frame's nodes; where one that starts so is, or -1 */
static int heard(const char *label)
{
    int n;
    frame();
    const capk__node *all = capk__access_nodes(&n);
    for (int i = 0; i < n; i++) if (!strncmp(all[i].label, label, strlen(label))) return i;
    return -1;
}

/* lines as "x0 y0 x1 y1 text", a paragraph to each string of want */
static void one_page(const char *what, const char *const *lines, const char *const *want)
{
    capk_pdf_line l[40];
    int n = 0, k = 0;
    for (; lines[n]; n++) {
        int at = 0;
        capk_pdf_box *b = &l[n].box;
        if (sscanf(lines[n], "%f %f %f %f %n", &b->x0, &b->y0, &b->x1, &b->y1, &at) != 4) abort();
        l[n].text = lines[n] + at;
    }
    paragraph *p;
    int got = paragraphs(l, n, &p);
    while (want[k]) k++;
    CHECK(got == k, "%s: %d paragraphs, not %d", what, got, k);
    for (int i = 0; i < got && i < k; i++) CHECK(!strcmp(p[i].text, want[i]), "%s: [%s], not [%s]", what, p[i].text, want[i]);
    free(p);
}
static void check_paragraphs(void)
{
#define L (const char *const[])
    one_page("indented", L{ "58 79 204 92 It was a bright cold", "34 94 204 107 day in the harbour, and the", "34 108 156 119 internationalization.",
                            "58 122 204 135 It was a bright cold", "34 137 204 150 day.", NULL },
             L{ "It was a bright cold day in the harbour, and the internationalization.", "It was a bright cold day.", NULL });
    one_page("spaced", L{ "34 100 300 112 One two three", "34 114 300 126 four.", "34 140 300 152 Five six", "34 154 300 166 seven", NULL },
             L{ "One two three four.", "Five six seven", NULL });
    one_page("double spaced", L{ "34 100 300 112 One two three", "34 126 300 138 four five six", "34 152 290 164 seven eight nine", "34 190 300 202 ten", NULL },
             L{ "One two three four five six seven eight nine", "ten", NULL });
    one_page("a heading", L{ "34 100 200 124 Heading", "34 126 300 138 Text", "34 140 300 152 goes on", NULL }, L{ "Heading", "Text goes on", NULL });
    one_page("a list", L{ "34 100 300 112 \342\200\242 one thing that is long", "44 114 120 126 enough", "34 128 300 140 \342\200\242 another", "34 142 300 154 12. third", NULL },
             L{ "\342\200\242 one thing that is long enough", "\342\200\242 another", "12. third", NULL });
    one_page("short lines", L{ "34 100 300 112 The first of these lines is long", "34 114 90 126 a verse", "34 128 100 140 of three", NULL },
             L{ "The first of these lines is long a verse", "of three", NULL });
    one_page("centered", L{ "100 100 300 112 A title that is in", "150 114 250 126 the middle", NULL }, L{ "A title that is in the middle", NULL });
    one_page("hyphens", L{ "34 100 300 112 a foot-", "34 114 300 126 ball, so\302\255", "34 128 300 140 lar and \357\277\276", "34 142 300 154 x \002", NULL },
             L{ "a foot-ball, solar and - x", NULL });
    one_page("Hebrew", L{ "34 100 300 112 \327\251\327\234\327\225\327\235 \327\242\327\225\327\234\327\235", "200 114 300 126 \327\251\327\234\327\225\327\235.",
                          "34 128 276 140 \327\251\327\234\327\225\327\235 \327\242", NULL },
             L{ "\327\251\327\234\327\225\327\235 \327\242\327\225\327\234\327\235 \327\251\327\234\327\225\327\235.", "\327\251\327\234\327\225\327\235 \327\242", NULL });
    one_page("Japanese", L{ "34 100 300 112 \346\227\245\346\234\254", "34 114 300 126 \350\252\236", NULL }, L{ "\346\227\245\346\234\254\350\252\236", NULL });
    one_page("no places", L{ "34 100 300 400 One.", "34 100 300 400 Two", NULL }, L{ "One. Two", NULL });
    one_page("nothing", L{ "0 0 0 0 \001", "0 0 9 9  ", NULL }, L{ NULL });
#undef L
    /* noise, and long ones: none too long, none cut in a character */
    for (int round = 0; round < 3000; round++) {
        char text[60][90];
        capk_pdf_line l[60];
        int n = rand() % 60;
        for (int i = 0; i < n; i++) {
            int len = round % 2 ? rand() % 30 : 80;
            for (int k = 0; k < len; k++) text[i][k] = round % 2 ? (char)(rand() % 255 + 1) : k % 9 ? 'x' : ' ';
            text[i][len] = 0;
            l[i] = (capk_pdf_line){ text[i], { (float)(rand() % 40), (float)(i * 12 + rand() % 9), (float)(rand() % 90), (float)(i * 12 + rand() % 14) } };
            if (round % 5 == 0) l[i].box = l[0].box;
        }
        paragraph *p;
        int got = paragraphs(l, n, &p);
        for (int i = 0; i < got; i++) CHECK(p[i].text[0] && strlen(p[i].text) < 3300, "%zu bytes in one", strlen(p[i].text));
        free(p);
    }
}

/* the same PDF for who does not see it */
static int await_words(const char *label)
{
    for (int i = 0; i < 100; i++) { if (heard(label) >= 0) return 1; pump(30); }
    return 0;
}
static void check_read_out(void)
{
    static const char *const order[] = { "Page 1 of 40", "The keeper", "It was a bright cold day in the harbour, and the gulls had been up since before anybody else.",
                                         "The keeper walked slowly along the well-known wall.", "Right of it was the sea, wide and grey as stone." };
    CHECK(__atomic_load_n(&pdf_texts, __ATOMIC_ACQUIRE) == 0, "pages are read with nobody to read them to");
    capk__access_begin();
    CHECK(press("sample") && now->pdf, "the PDF does not open");
    pdfview_mode(now->single = 0, now->invert = 0);
    pdfview_go((place){ 0, 0 });
    await_words("The keeper");
    pump(300);                                  /* and the pages after it */
    int n, at = heard("Page 1 of 40");
    const capk__node *all = capk__access_nodes(&n);
    CHECK(at > 0 && (all[0].kind & 15) == CAPK_LIST && all[0].at == 0 && all[0].most == 40000, "the pages cannot be scrolled");
    if (at < 0) { for (int i = 0; i < n; i++) printf("  node %d: %d [%.60s]\n", i, all[i].kind, all[i].label); return; }
    for (int i = 0; i < 5; i++) CHECK(at >= 0 && at + i < n && !strcmp(all[at + i].label, order[i]), "%d is [%s]", i, at + i < n ? all[at + i].label : "");
    capk_box v = pdf_box(&the_app), b = all[at + 4].box;
    CHECK(b.x > v.x + v.w / 2 && b.x + b.w <= v.x + v.w && b.y > v.y + v.w * 120 / 612 && b.y < v.y + v.w * 124 / 612, "the right column is at %d, %d", b.x, b.y);
    int texts = __atomic_load_n(&pdf_texts, __ATOMIC_ACQUIRE);
    CHECK(texts <= 6, "%d pages read for one screen", texts);
    pump(300);
    CHECK(texts == __atomic_load_n(&pdf_texts, __ATOMIC_ACQUIRE), "a page is read again");
    tap((float)(all[at].box.x + all[at].box.w / 2), (float)(all[at].box.y + all[at].box.h / 2)); pump(350);
    CHECK(has("BOOKMARKS"), "a tap on the page's number shows no bars");
    CHECK(heard("LIBRARY") >= 0 && heard("The keeper walked") > heard("LIBRARY"), "the bars are not read before the page");
    middle();
    pdfview_go((place){ 39, 0 });
    pump(50);
    heard("");
    all = capk__access_nodes(&n);
    CHECK((all[0].kind & 15) == CAPK_LIST && all[0].at == all[0].most, "past the end it goes on");

    pdfview_mode(now->single = 1, 0);
    pdfview_go((place){ 0, 0 });
    CHECK(await_words("The keeper") && heard("The page before") < 0 && heard("The next page") > heard("Right of it"), "a single page is not read");
    tap(1000, 1200); await_words("Page number 2");
    CHECK(heard("Page number 2 and more") > heard("Page 2 of 40"), "nor the one it turns to");
    tap(1000, 1200);
    CHECK(await_words("Page 3 of 40, a picture without text"), "a scan is not told of");
    drag(900, 1200, 500, 1200, 1);
    for (int i = 0; i < 40; i++) { tap(1000, 1200); pump(10); }
    CHECK(await_words("Page number 40") && heard("The next page") < 0, "the last page is not read");
    activity.sdkVersion = 34;
    launch(1);
    pump(50);
    CHECK(heard("Page 40 of 40, as a picture") >= 0, "an older Android is not told of");
    activity.sdkVersion = 37;
    middle();
    press("LIBRARY");
    pump(100);
    capk__access = NULL;
}

static void check_pdf(void)
{
    capk_box b;
    CHECK(press("sample") && in_book() && now->pdf && pdfview_pages() == 40, "the PDF does not open");
    shot("pdf");
    int drawn = __atomic_load_n(&pdf_draws, __ATOMIC_ACQUIRE);
    pump(300);
    CHECK(drawn == __atomic_load_n(&pdf_draws, __ATOMIC_ACQUIRE) && drawn <= 5, "%d draws for one screen, or it goes on", drawn);
    drag(500, 2000, 500, 200, 1); pump(0);
    place at = pdfview_place();
    CHECK(at.a == 1, "a drag of 1800 pixels is on page %d", at.a + 1);
    drag(500, 1800, 500, 1000, 0); pump(0);
    CHECK(pdfview_place().a * 10000 + pdfview_place().b > at.a * 10000 + at.b + 8000, "a fling does not fly on");
    shot("pdf-scroll");
    drag(500, 300, 500, 2300, 0); pump(0);
    drag(500, 300, 500, 2300, 0); pump(0);
    drag(500, 300, 500, 2300, 0); pump(0);
    CHECK(pdfview_place().a == 0 && pdfview_place().b == 0, "the top is page %d at %d", pdfview_place().a + 1, pdfview_place().b);
    tap(300, 900); tap(304, 903); pump(0);
    CHECK(pdfview_zoomed() > 2.4f && !bars, "a double tap does not zoom");
    shot("pdf-zoom");
    CHECK(strstr(logged, "x2400 of 2700x") || strstr(logged, "of 2700x"), "nothing is drawn sharp");
    tap(300, 900); tap(304, 903); pump(0);
    CHECK(pdfview_zoomed() == 1, "another does not zoom out");
    pinch(2); pump(0);
    CHECK(pdfview_zoomed() > 1.8f && pdfview_zoomed() < 2.2f, "a pinch zooms to %g", (double)pdfview_zoomed());
    pinch(0.3f); pump(0);
    CHECK(pdfview_zoomed() == 1, "or does not zoom out");

    middle();
    CHECK(has("BOOKMARKS") && has("SEARCH"), "no bars on a PDF");
    shot("pdf-bars");
    CHECK(press("SETTINGS") && press("SINGLE") && press("INVERT"), "no settings");
    shot("pdf-look");
    middle();
    pdfview_go((place){ 0, 0 });
    tap(1000, 1200); pump(0);
    CHECK(pdfview_place().a == 1, "a tap does not turn a single page");
    drag(900, 1200, 300, 1200, 0); pump(0);
    CHECK(pdfview_place().a == 2, "nor a swipe");
    shot("pdf-single");
    drag(900, 1200, 800, 1200, 1); pump(0);
    CHECK(pdfview_place().a == 2, "a short drag turns it");

    /* zoomed: it pans, and at its edges goes on to the next page, as zoomed as it was */
    tap(540, 1200); tap(540, 1200); pump(0);
    CHECK(pdfview_zoomed() > 2.4f, "a double tap does not zoom a single page");
    tap(1000, 1200); pump(350);
    CHECK(pdfview_place().a == 3 && pdfview_place().b == 0 && pdfview_zoomed() > 2.4f, "a tap at the side of a zoomed page is at %d, %d",
          pdfview_place().a, pdfview_place().b);
    int across = pdfview_across();
    drag(540, 1800, 560, 1000, 1); pump(0);
    place down = pdfview_place();
    CHECK(down.a == 3 && down.b > 1000 && pdfview_across() == across, "a drag down goes to %d, %d, and across from %d to %d",
          down.a, down.b, across, pdfview_across());
    launch(1);
    CHECK(pdfview_zoomed() > 2.4f && abs(pdfview_place().b - down.b) < 5 && pdfview_across() == across, "a restart loses the zoom, or %d is %d",
          down.b, pdfview_place().b);
    for (int i = 0; i < 4 && pdfview_place().a == 3; i++) { drag(540, 2000, 540, 400, 1); pump(0); }
    CHECK(pdfview_place().a == 4 && pdfview_zoomed() > 2.4f, "a drag on from its bottom does not turn the page: %d, %d",
          pdfview_place().a, pdfview_place().b);
    drag(540, 600, 540, 2000, 1); pump(0);
    CHECK(pdfview_place().a == 3 && pdfview_place().b > 3000, "nor one from its top back: %d, %d", pdfview_place().a, pdfview_place().b);
    drag(900, 1200, 500, 1200, 1); pump(0);
    CHECK(pdfview_place().a == 3 && pdfview_across() > across + 100, "a drag across does not pan");
    drag(900, 1200, 500, 1200, 1); pump(0);
    drag(1000, 1200, 800, 1200, 1);
    frame();
    event(AMOTION_EVENT_ACTION_DOWN, 1000, 1200, 1, 0, 0);
    for (int i = 1; i < 9; i++) { event(AMOTION_EVENT_ACTION_MOVE, 1000 - 60 * (float)i, 1200, 1, 0, 0); frame(); }
    shot("pdf-zoom-swipe");
    event(AMOTION_EVENT_ACTION_UP, 520, 1200, 1, 0, 0); pump(0);
    CHECK(pdfview_place().a == 4 && pdfview_place().b == 0 && pdfview_across() < 300, "a swipe from its right edge is at %d, %d, across %d",
          pdfview_place().a, pdfview_place().b, pdfview_across());
    tap(540, 1200); tap(540, 1200); pump(0);
    CHECK(pdfview_zoomed() == 1 && pdfview_place().a == 4, "it does not zoom out");
    tap(100, 1200); pump(0); tap(100, 1200); pump(0);
    CHECK(pdfview_place().a == 2, "a tap does not turn back");
    for (int i = 0; i < 4; i++) { tap(1000, 1200); pump(0); }
    CHECK(pdfview_place().a == 6, "page 7 is not shown");
    shot("pdf-damaged");
    middle();
    CHECK(press("MARK") && now->nmarks == 1, "MARK does not mark a PDF");
    CHECK(press("SEARCH"), "no SEARCH");
    type("Needle\n");
    pump(100);
    const hit *h;
    int n = pdfview_hits(&h);
    CHECK(n == 2 && !pdfview_searching() && h[0].at.a == 1 && h[1].at.a == 4 && h[0].n == 2, "%d pages found, not 2", n);
    shot("pdf-found");
    CHECK(press("Page 5") && pdfview_place().a == 4, "a result does not open");
    shot("pdf-marked");
    launch(1);
    CHECK(in_book() && now->pdf && pdfview_place().a == 4 && now->single && now->invert, "a restart loses the PDF's place");
    middle();
    CHECK(find_button("LIBRARY", &b) && press("LIBRARY"), "no LIBRARY");
    pump(100);
    CHECK(__atomic_load_n(&pdf_open_now, __ATOMIC_ACQUIRE) == 0, "a PDF stays open");
}

static void check_files(void)
{
    char path[500];
    capk_set_theme(&the_app, CAPK_LIGHT);
    CHECK(press("FOLDERS") && has("Books"), "no folders");
    CHECK(press("Books") && has("sample.pdf") && has("bad.pdf") && !has("notes.txt"), "a folder does not show its books");
    shot("folders");
    CHECK(press("bad.pdf") && in_book() && pdfview_error(), "a damaged PDF opens");
    shot("bad");
    CHECK(!has("SEARCH") && !has("SETTINGS"), "a book that does not open can be searched");
    CHECK(press("LIBRARY") && !in_book(), "and does not close");
    press("LIBRARY");

    /* Open with: a file that is in shared storage, then one that must be copied */
    snprintf(path, sizeof path, "%s/other.epub", dir);
    bytes e = make_epub(0);
    write_file(path, e.d, e.n);
    free(e.d);
    given_fd = open(path, O_RDONLY);
    snprintf(given_name, sizeof given_name, "a/b.epub");
    launch(0);
    CHECK(in_book() && reads_epub() && strstr(kept.path, "/data/books/") && strstr(kept.path, "/a_b.epub"), "a given file is open as %s", kept.path);
    CHECK(is_copy(&the_app, kept.path) && !access(kept.path, R_OK), "there is no copy");
    given_fd = open(path, O_RDONLY);            /* another while one is open */
    launch(0);
    CHECK(in_book() && reads_epub() && epubview_place().a == 0, "a second one does not open");
    snprintf(path, sizeof path, "%s", kept.path);
    middle();
    CHECK(press("SETTINGS") && press("DELETE") && in_book() && press("TAP AGAIN") && !in_book() && access(path, F_OK),
          "the copy is not deleted");
    /* from shared storage: the file itself with access to all files, else a copy, though the
       path opens for now */
    for (all_files = 1; all_files >= 0; all_files--) {
        snprintf(path, sizeof path, "%s/storage/Books/sample.epub", dir);
        given_fd = open(path, O_RDONLY);
        snprintf(given_name, sizeof given_name, "given.epub");
        launch(0);
        CHECK(in_book() && is_copy(&the_app, kept.path) == !all_files, "access %d: open as %s", all_files, kept.path);
        middle();
        if (all_files) press("LIBRARY");
    }
    /* another book of the same name is another copy */
    char first[PATH];
    snprintf(first, sizeof first, "%s", kept.path);
    snprintf(path, sizeof path, "%s/other.epub", dir);
    given_fd = open(path, O_RDONLY);
    launch(0);
    CHECK(in_book() && is_copy(&the_app, kept.path) && strcmp(first, kept.path) && !access(first, R_OK),
          "two books of one name share the copy %s", kept.path);
    /* a book that was read and then deleted is not listed, and hides no other */
    all_files = 1;
    snprintf(path, sizeof path, "%s/storage/Books/sample.pdf", dir);
    launch(0);
    int n = count();
    open_book(&the_app, path);
    pump(50);
    close_book(&the_app);
    unlink(path);
    launch(0);
    press("The capk");
    middle();
    press("LIBRARY");
    CHECK(count() == n - 1 && !has("sample"), "%d books listed of %d with one deleted", count(), n);
    all_files = 0;
    launch(0);
    CHECK(has("ALLOW FILES"), "nothing asks for access");
    nbooks = 0;                                 /* (leaked: only the picture is wanted) */
    shot("no-access");
    CHECK(press("ALLOW FILES") && all_files, "ALLOW FILES does not ask");
}

int main(int argc, char **argv)
{
    if (argc < 11) return 2;
    char path[500];
    snprintf(dir, sizeof dir, "%s", argv[1]);
    for (int i = 0; i < 9; i++) font_file[i] = argv[2 + i];
    static const char *const made[] = { "", "/data", "/data/books", "/storage", "/storage/Books", "/storage/Android" };
    for (size_t i = 0; i < sizeof made / sizeof *made; i++) { snprintf(path, sizeof path, "%s%s", dir, made[i]); mkdir(path, 0700); }
    snprintf(path, sizeof path, "%s/data/library.txt", dir); unlink(path);
    bytes e = make_epub(1), p = make_pdf(40);
    snprintf(path, sizeof path, "%s/storage/Books/sample.epub", dir); write_file(path, e.d, e.n);
    snprintf(path, sizeof path, "%s/storage/Books/sample.pdf", dir); write_file(path, p.d, p.n);
    snprintf(path, sizeof path, "%s/storage/Books/bad.pdf", dir); write_file(path, "not at all a PDF", 16);
    snprintf(path, sizeof path, "%s/storage/Books/notes.txt", dir); write_file(path, "no book", 7);
    snprintf(path, sizeof path, "%s/storage/Android/hidden.pdf", dir); write_file(path, p.d, p.n);
    free(e.d); free(p.d);
    static char data[500];
    snprintf(data, sizeof data, "%s/data", dir);
    activity.internalDataPath = data;
    activity.sdkVersion = 37;
    the_app.activity = &activity;
    the_app.dpi = 420;
    size_screen(1080, 2400);
    launch(0);
    pump(100);
    CHECK(nbooks == 3 && count() == 3, "%d books found, not 3", nbooks);
    check_epub();
    check_pdf();
    check_paragraphs();
    check_read_out();
    check_files();
    CHECK(!strstr(logged, "cannot"), "something failed: %s", strstr(logged, "cannot"));
    if (!fails) printf("ok   read: library, EPUB and PDF, places, marks, search, links, open with; %d checks\n", checks);
    close_book(&the_app);
    pump(200);
    return fails != 0;
}
