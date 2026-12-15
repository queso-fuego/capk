/* read: a reader for PDF and EPUB books. The library lists the books on the phone, the ones being
 * read first; a book fills the screen, and a tap in its middle brings up the bars. What is
 * particular to each kind is in pdfview.c and epubview.c; here are the screens, the lists over
 * them, and the fingers. */
#include "views.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <android/looper.h>
#include <time.h>
#include <unistd.h>

enum { LIBRARY, FOLDERS, READING };     /* screens */
enum { NONE, CONTENTS, MARKS, FIND, LOOK };     /* over a book */

static struct {                         /* survives a restart: see capk_keep */
    int screen;
    char dir[PATH];                     /* the folder browsed */
    char path[PATH];                    /* the book open, when READING */
    float library_y, folder_y;          /* scrolled, in pixels */
} kept = { LIBRARY, STORAGE, "", 0, 0 };

static capk_app *app;
static capk_font *ui;                   /* for titles and lists; NULL: the 5x7 font */
static fonts serif, sans;
static book *now;                       /* the one open */
static char problem[160];               /* why it does not show */
static int bars, panel;
static float panel_y;                   /* the panel's list, scrolled */
static int allowed;                     /* all files can be read */

typedef struct { char name[256]; int folder; } entry;
static entry *entries;                  /* of kept.dir */
static int nentries;

static char query[128];                 /* what to search for */
static int asked;                       /* a search was made of it */
static place before_link[16];           /* where links were followed from */
static int nbefore;

static float slide, slide_to;           /* a page pushed sideways, and where it is going */
static float fling_x, fling_y;          /* pixels a second */
static float pulled;                    /* how far a zoomed page was pulled on past its top or bottom */
static int moving;                      /* sliding or flying on by itself */
static int slider = -1;                 /* the slider's permille while a finger is on it */
static int tap_fd = -1, tap_x, tap_y;   /* a tap on a PDF waits: it may be the first of two */
static int sure;                        /* DELETE COPY was tapped once */

/* ------------------------------------------------------------------ colors and boxes */

static const palette light = {
    RGB(255, 253, 245), RGB(224, 228, 238), RGB(200, 207, 224), RGB(36, 34, 30), RGB(122, 116, 104),
    RGB(226, 222, 210), RGB(52, 84, 150), RGB(255, 255, 255), RGB(36, 86, 170), RGB(255, 222, 120),
};
static const palette sepia = {
    RGB(244, 232, 206), RGB(226, 208, 172), RGB(208, 186, 144), RGB(66, 48, 30), RGB(134, 112, 84),
    RGB(220, 202, 168), RGB(140, 80, 30), RGB(255, 248, 232), RGB(140, 66, 20), RGB(240, 196, 96),
};
static const palette dark = {
    RGB(20, 20, 22), RGB(36, 40, 50), RGB(58, 66, 84), RGB(206, 202, 192), RGB(134, 132, 126),
    RGB(44, 46, 52), RGB(130, 165, 230), RGB(16, 20, 30), RGB(140, 180, 240), RGB(110, 88, 20),
};
static const palette *colors(const capk_app *a)
{
    return a->dark ? &dark : kept.screen == READING && now && !now->pdf && look_of.sepia ? &sepia : &light;
}

static int scale(capk_app *a) { return capk_dp(a, 2.0f); }
static int margin(capk_app *a) { return capk_dp(a, 16); }
static int bar_h(capk_app *a) { return capk_dp(a, 56); }
static int px_big(capk_app *a) { return capk_dp(a, 17); }
static int px_small(capk_app *a) { return capk_dp(a, 13); }
static int in_book(void) { return kept.screen == READING && now; }
static int listing(void) { return !in_book() || panel == CONTENTS || panel == MARKS || panel == FIND; }
static const char *broken(void)                 /* why the open book does not show, or NULL */
{
    return *problem ? problem : now && now->pdf ? pdfview_error() : NULL;
}
static int reads_epub(void) { return in_book() && !now->pdf; }

static int lowest(capk_app *a)                  /* above the keyboard, or the system's bar */
{
    int up = a->keyboard_up ? a->keyboard_height : 0;
    return a->height - (up > a->safe_bottom ? up : a->safe_bottom);
}
static capk_box top_bar(capk_app *a)
{
    int h = bar_h(a) + (listing() ? 0 : capk_dp(a, 30));        /* a book's has its title too */
    capk_box b = { 0, 0, a->width, a->safe_top + h };
    return b;
}
static int look_rows_h(capk_app *a);
static capk_box bottom_bar(capk_app *a)
{
    int h = bar_h(a), low = lowest(a);
    if (!listing() && broken()) h = 0;
    else if (!listing()) h = panel == LOOK ? look_rows_h(a) : h + capk_dp(a, 48);    /* and the slider */
    else if (in_book() && (panel == FIND || now->pdf)) h = 0;
    capk_box b = { 0, low - h, a->width, a->height - low + h };
    return b;
}
static capk_box button(capk_app *a, int i, int n)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8), y = lowest(a) - bar_h(a);
    capk_box row = { s.x + m, y + m, s.w - 2 * m, bar_h(a) - 2 * m };
    return capk_cell(row, i, n, m);
}
static capk_box top_button(capk_app *a, int right, int i, int w)       /* i-th from that side, w dp wide */
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8), pw = capk_dp(a, (float)w), step = pw + m;
    capk_box b = { right ? s.x + s.w - (i + 1) * step : s.x + m + i * step, s.y + m, pw, bar_h(a) - 2 * m };
    return b;
}
static capk_box theme_box(capk_app *a)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8), w = CAPK_THEME_W * scale(a);
    capk_box b = { s.x + s.w - w - m, s.y + m, w, bar_h(a) - 2 * m };
    return b;
}
static capk_box view(capk_app *a)               /* between the bars, for lists */
{
    int top = top_bar(a).h;
    capk_box b = { 0, top, a->width, bottom_bar(a).y - top };
    return b;
}
static capk_box pdf_box(capk_app *a) { return capk_safe(a); }

static int footer_h(capk_app *a) { return capk_dp(a, 28); }
static capk_box text_box(capk_app *a)           /* an EPUB's page */
{
    static const int side[3] = { 12, 24, 44 };
    capk_box s = capk_safe(a);
    int m = capk_dp(a, (float)side[look_of.margin]), t = capk_dp(a, 12);
    capk_box b = { s.x + m, s.y + t, s.w - 2 * m, s.h - t - footer_h(a) };
    if (b.w < capk_dp(a, 80)) b.w = capk_dp(a, 80);
    if (b.h < capk_dp(a, 80)) b.h = capk_dp(a, 80);
    return b;
}
static capk_box slider_box(capk_app *a)         /* the whole row; the track is inside */
{
    capk_box s = capk_safe(a);
    capk_box b = { s.x + margin(a), bottom_bar(a).y, s.w - 2 * margin(a), capk_dp(a, 48) };
    return b;
}
static int track_w(capk_app *a) { return slider_box(a).w - capk_dp(a, 96); }

/* ------------------------------------------------------------------ text */

static int text_w(int px, const char *s) { return ui ? capk_font_width(ui, px, s) : capk_text_width(px / 9 > 1 ? px / 9 : 1, s); }
static void text_at(capk_canvas *c, int px, int x, int y, uint32_t color, const char *s)
{
    if (ui) capk_font_text(c, ui, x, y, px, color, s);
    else capk_text(c, x, y + px / 9, px / 9 > 1 ? px / 9 : 1, color, s);
}
static int line_h(int px) { return ui ? capk_font_line(ui, px) : px * 10 / 9; }

/* s cut to w pixels, with "..." if it is wider */
static void text_cut(capk_canvas *c, int px, int x, int y, int w, uint32_t color, const char *s)
{
    char d[300];
    snprintf(d, sizeof d - 4, "%s", s);
    size_t n = strlen(d);
    if (text_w(px, d) > w)
        do {
            do n--; while (n && ((unsigned char)d[n] & 0xc0) == 0x80);
            strcpy(d + n, "...");
        } while (n && text_w(px, d) > w);
    text_at(c, px, x, y, color, d);
}

/* ------------------------------------------------------------------ folders */

static int by_name(const void *x, const void *y)               /* folders first */
{
    const entry *a = x, *b = y;
    return a->folder != b->folder ? b->folder - a->folder : strcasecmp(a->name, b->name);
}

static void browse(capk_app *a, const char *dir)
{
    char d[PATH];
    snprintf(d, sizeof d, "%s", dir);
    if (strcmp(d, kept.dir)) kept.folder_y = 0;
    snprintf(kept.dir, sizeof kept.dir, "%s", d);
    kept.screen = FOLDERS;
    nentries = 0;
    DIR *f = opendir(kept.dir);
    for (struct dirent *de; f && (de = readdir(f)); ) {
        int folder = de->d_type == DT_DIR;
        if (de->d_name[0] == '.' || (!folder && !is_book(de->d_name)) || strlen(de->d_name) >= sizeof entries->name) continue;
        entry *more = realloc(entries, (size_t)(nentries + 1) * sizeof *more);
        if (!more) break;
        entries = more;
        snprintf(entries[nentries].name, sizeof entries->name, "%s", de->d_name);
        entries[nentries++].folder = folder;
    }
    if (f) closedir(f);
    if (nentries) qsort(entries, (size_t)nentries, sizeof *entries, by_name);
    LOGI("read: browsing %s, %d entries", kept.dir, nentries);
    capk_redraw(a);
}

static void up(capk_app *a)
{
    char d[PATH];
    snprintf(d, sizeof d, "%s", kept.dir);
    char *slash = strrchr(d, '/');
    if (!strcmp(kept.dir, STORAGE) || !slash) { kept.screen = LIBRARY; capk_redraw(a); return; }
    *slash = 0;
    browse(a, d);
}

/* ------------------------------------------------------------------ opening a book */

static void changed(capk_app *a) { capk_redraw(a); }

/* what is true of the book now, for the library */
static void note_place(void)
{
    if (!now || broken()) return;
    place at;
    int permille, pages, zoom = 100, across = 500;
    if (now->pdf) {
        if (!(pages = pdfview_pages())) return;
        zoom = (int)lroundf(pdfview_zoomed() * 100);
        across = pdfview_across();
        at = pdfview_place();
        permille = pages > 1 ? at.a * 1000 / (pages - 1) : 1000;
    } else {
        if (epubview_page(&pages) < 0) return;
        at = epubview_place();
        permille = epubview_permille();
    }
    if (at.a == now->at.a && at.b == now->at.b && permille == now->permille && zoom == now->zoom && across == now->across) return;
    if (at.a != now->at.a || !now->pdf) LOGI("read: at %s %d, %d, %d%%", now->pdf ? "page" : "chapter", at.a + 1, at.b, permille / 10);
    now->at = at;
    now->permille = permille;
    now->zoom = zoom;
    now->across = across;
    library_changed();
}

static void stop(capk_app *a)
{
    moving = 0;
    slide = fling_x = fling_y = 0;
    capk_animate(a, 0);
}

static void close_book(capk_app *a)
{
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    stop(a);
    if (now) { note_place(); now->read = time(NULL); library_changed(); library_save(a); library_sort(); }
    epubview_close();
    pdfview_close();
    now = NULL;
    *problem = *query = *kept.path = 0;
    asked = bars = panel = nbefore = sure = 0;
    slider = -1;
    if (kept.screen == READING) kept.screen = LIBRARY;
    capk_redraw(a);
}

static void open_book(capk_app *a, const char *file)
{
    char path[PATH], err[120];
    snprintf(path, sizeof path, "%s", file);
    close_book(a);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        LOGE("read: %s does not open: %s", path, strerror(errno));
        capk_toast(a, "That book does not open");
        return;
    }
    char head[1024] = "";
    ssize_t n = read(fd, head, sizeof head);
    int64_t size = lseek(fd, 0, SEEK_END);
    int pdf = n > 4 && memcmp(head, "PK\3\4", 4) != 0;          /* a PDF may have something before %PDF */
    book *b = library_book(path, size, pdf);
    if (!b) { close(fd); return; }
    b->read = time(NULL);
    library_changed();
    now = b;
    kept.screen = READING;
    snprintf(kept.path, sizeof kept.path, "%s", path);
    LOGI("read: opening %s, %lld bytes", path, (long long)size);
    if (pdf) {
        lseek(fd, 0, SEEK_SET);
        if (pdfview_open(a, fd, b->at, b->single, b->invert, changed)) snprintf(problem, sizeof problem, "out of memory");
        else if (b->zoom > 100) pdfview_set_zoom(b->zoom, b->across);
    } else {
        close(fd);
        if (epubview_open(a, path, b->at, err, sizeof err, changed)) snprintf(problem, sizeof problem, "%s", err);
        else {
            char *title = strdup(epubview_book()->title), *author = strdup(epubview_book()->author);
            if (title) { free(b->title); b->title = title; }
            if (author) { free(b->author); b->author = author; }
        }
    }
    capk_redraw(a);
}

static int64_t copy_to(int fd, const char *path)                /* its size, or -1 */
{
    static char buf[65536];
    int out = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    int64_t size = 0;
    ssize_t n = -1;
    while (out >= 0 && (n = read(fd, buf, sizeof buf)) > 0) {
        if (write(out, buf, (size_t)n) != n) { n = -1; break; }
        size += n;
    }
    if (out >= 0 && close(out)) n = -1;
    if (n < 0) { LOGE("read: cannot copy to %s: %s", path, strerror(errno)); unlink(path); return -1; }
    return size;
}

/* the folder of copies, with a / after it */
static void copies(capk_app *a, char *dir, size_t n) { snprintf(dir, n, "%s/books/", a->activity->internalDataPath); }
static int is_copy(capk_app *a, const char *path)
{
    char dir[PATH];
    if (!a->activity) return 0;
    copies(a, dir, sizeof dir);
    return !strncmp(path, dir, strlen(dir));
}

/* A file another app wants shown. If it is in shared storage and all files can be read, that one
   is opened; else a copy, since the permission that came with the link ends with this activity
   (until then the file's path opens too, so that it does says nothing). */
static void open_given(capk_app *a, int fd, const char *name)
{
    char link[64], path[PATH], real[PATH + 64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, path, sizeof path - 1);
    path[n > 0 ? n : 0] = 0;
    static const char *const same[] = { STORAGE "/", "/mnt/user/0/emulated/0/", "/data/media/0/" };
    for (size_t i = 0; allowed && i < sizeof same / sizeof *same; i++) {
        size_t k = strlen(same[i]);
        if (strncmp(path, same[i], k)) continue;
        snprintf(real, sizeof real, "%s/%s", STORAGE, path + k);
        if (!access(real, R_OK)) { close(fd); open_book(a, real); return; }
    }
    char dir[PATH - 260], safe[240];
    copies(a, dir, sizeof dir);
    mkdir(dir, 0700);
    /* in a folder named after its size, as another book may have the same name */
    int64_t length = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    n = (ssize_t)strlen(dir);
    snprintf(dir + n, sizeof dir - (size_t)n, "%lld/", (long long)(length > 0 ? length : 0));
    mkdir(dir, 0700);
    snprintf(safe, sizeof safe, "%s", name);
    for (char *p = safe; *p; p++) if (*p == '/' || (unsigned char)*p < ' ') *p = '_';
    snprintf(path, sizeof path, "%s%s%s", dir, *safe == '.' ? "_" : "", safe);
    int64_t size = copy_to(fd, path);
    close(fd);
    if (size > 0) { LOGI("read: copied %s, %lld bytes", safe, (long long)size); open_book(a, path); }
    else capk_toast(a, "That book could not be read");
}

static void delete_copy(capk_app *a)
{
    book *b = now;
    if (!b || !is_copy(a, b->path)) return;
    unlink(b->path);
    char dir[PATH];
    snprintf(dir, sizeof dir, "%s", b->path);
    *strrchr(dir, '/') = 0;
    rmdir(dir);
    close_book(a);
    library_forget(b);
    b->here = 0;
    library_sort();
}

/* ------------------------------------------------------------------ going places */

static int can_turn(int by)
{
    int n;
    if (now->pdf) { int to = pdfview_place().a + by; return to >= 0 && to < pdfview_pages(); }
    int i = epubview_page(&n), chapter = epubview_place().a + by;
    return (i >= 0 && i + by >= 0 && i + by < n) || (chapter >= 0 && chapter < epubview_book()->nch);
}
static void turn(capk_app *a, int by)
{
    if (!now || broken() || !can_turn(by)) return;
    if (now->pdf) pdfview_turn(by);
    else epubview_turn(by);
    capk_redraw(a);
}

static void set_panel(capk_app *a, int which)
{
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    stop(a);
    panel = which;
    panel_y = 0;
    sure = 0;
    int i = which == CONTENTS ? epubview_contents() : -1;       /* where the place is, a third down */
    if (i > 0) panel_y = (float)(i * capk_dp(a, 48) - view(a).h / 3);
    capk_redraw(a);
}

static void go(capk_app *a, place at, int marked)      /* from a list */
{
    if (now->pdf) pdfview_go(at);
    else epubview_go(at, marked);
    set_panel(a, NONE);
    bars = 0;
}

static int marked_here(void)                            /* the first mark on what shows, or -1 */
{
    for (int i = 0; now && i < now->nmarks; i++)
        if (now->pdf ? now->marks[i].at.a == pdfview_place().a : epubview_shows(now->marks[i].at)) return i;
    return -1;
}
static void toggle_mark(capk_app *a)
{
    int i = marked_here(), was = i;
    char s[96], where[160];
    for (; i >= 0; i = marked_here()) library_unmark(now, i);
    if (was < 0 && now->pdf) {
        snprintf(s, sizeof s, "Page %d", pdfview_place().a + 1);
        library_mark(now, pdfview_place(), s);
    } else if (was < 0) {
        epubview_text(where, sizeof s);
        library_mark(now, epubview_place(), *where ? where : "A picture");
    }
    LOGI("read: %d marks", now->nmarks);
    capk_redraw(a);
}

static void find(capk_app *a)
{
    size_t n = strlen(query);
    while (n && query[n - 1] == ' ') query[--n] = 0;
    if (!n) return;
    asked = 1;
    panel_y = 0;
    if (!now->pdf) epubview_find(query);
    else if (pdfview_find(query)) capk_toast(a, "Searching a PDF needs Android 15");
    capk_keyboard(a, 0, NULL);
    capk_redraw(a);
}
static int can_find(capk_app *a) { return !now->pdf || (a->activity && a->activity->sdkVersion >= 35); }

static void on_text(capk_app *a, const char *utf8)
{
    if (panel != FIND) return;
    size_t n = strlen(query);
    for (const char *s = utf8; *s; s++) {
        if (*s == '\n') { query[n] = 0; find(a); return; }
        if ((unsigned char)*s >= ' ' && n < sizeof query - 5) query[n++] = *s;
    }
    query[n] = 0;
    asked = 0;
    capk_redraw(a);
}
static void erase(capk_app *a)
{
    size_t n = strlen(query);
    while (n && ((unsigned char)query[n - 1] & 0xc0) == 0x80) n--;
    if (n) query[n - 1] = 0;
    asked = 0;
    capk_redraw(a);
}

/* ------------------------------------------------------------------ lists */

typedef struct { char title[256], under[256], right[24]; int indent, dim, here; int from, to; } row;

static int count(void)
{
    const pdf_hit *p;
    const epub_hit *e;
    int more;
    if (!in_book()) {
        if (kept.screen == FOLDERS) return nentries + 1;
        int n = 0;
        while (n < nbooks && books[n]->here) n++;       /* library_sort puts those gone last */
        return n;
    }
    if (panel == CONTENTS) return epubview_book() ? epubview_book()->ntoc : 0;
    if (panel == MARKS) return now->nmarks;
    return !asked ? 0 : now->pdf ? pdfview_hits(&p, &more) : epubview_hits(&e, &more);
}
static int row_h(capk_app *a) { return capk_dp(a, in_book() && panel != FIND ? 48 : 64); }

static void get_row(int i, row *r)
{
    memset(r, 0, sizeof *r);
    if (!in_book() && kept.screen == FOLDERS) {
        if (!i) { snprintf(r->title, sizeof r->title, "%s", strcmp(kept.dir, STORAGE) ? ".." : "Library"); return; }
        snprintf(r->title, sizeof r->title, "%s", entries[i - 1].name);
        snprintf(r->under, sizeof r->under, "%s", entries[i - 1].folder ? "Folder" : is_book(r->title) == 2 ? "PDF" : "EPUB");
    } else if (!in_book()) {
        const book *b = books[i];
        snprintf(r->title, sizeof r->title, "%s", b->title);
        snprintf(r->under, sizeof r->under, "%s%s%.200s", b->pdf ? "PDF" : "EPUB", *b->author ? ", " : "", b->author);
        if (b->read) snprintf(r->right, sizeof r->right, "%d%%", b->permille / 10);
    } else if (panel == CONTENTS) {
        const contents *t = &epubview_book()->toc[i];
        snprintf(r->title, sizeof r->title, "%s", t->title);
        r->indent = t->level;
        r->here = i == epubview_contents();
    } else if (panel == MARKS) {
        snprintf(r->title, sizeof r->title, "%s", now->marks[i].text);
    } else if (now->pdf) {
        const pdf_hit *h;
        int more;
        pdfview_hits(&h, &more);
        snprintf(r->title, sizeof r->title, "Page %d", h[i].page + 1);
        snprintf(r->under, sizeof r->under, "%d found", h[i].n);
    } else {
        const epub_hit *h;
        const epub *b = epubview_book();
        int more, in = -1;
        epubview_hits(&h, &more);
        snprintf(r->title, sizeof r->title, "%s", h[i].text);
        r->from = h[i].from;
        r->to = h[i].to;
        for (int k = 0; k < b->ntoc && b->toc[k].chapter <= h[i].at.a; k++) in = k;
        if (in >= 0) snprintf(r->under, sizeof r->under, "%s", b->toc[in].title);
        else snprintf(r->under, sizeof r->under, "Part %d", h[i].at.a + 1);
    }
}

static void pick(capk_app *a, int i)            /* a row tapped */
{
    char path[2 * PATH];
    int more;
    if (i < 0 || i >= count()) return;
    if (!in_book() && kept.screen == FOLDERS) {
        if (!i) { up(a); return; }
        snprintf(path, sizeof path, "%s/%s", kept.dir, entries[i - 1].name);
        if (strlen(path) >= PATH) return;
        if (entries[i - 1].folder) browse(a, path);
        else open_book(a, path);
    } else if (!in_book()) {
        open_book(a, books[i]->path);
    } else if (panel == CONTENTS) {
        epubview_go_contents(i);
        set_panel(a, NONE);
        bars = 0;
    } else if (panel == MARKS) {
        go(a, now->marks[i].at, 0);
    } else if (now->pdf) {
        const pdf_hit *h;
        pdfview_hits(&h, &more);
        place at = { h[i].page, (int)((h[i].y > 0.15f ? h[i].y - 0.15f : 0) * 10000) };
        go(a, at, 0);
    } else {
        const epub_hit *h;
        epubview_hits(&h, &more);
        go(a, h[i].at, h[i].len);
    }
}

static float *scroll_of(void) { return in_book() ? &panel_y : kept.screen == FOLDERS ? &kept.folder_y : &kept.library_y; }

static capk_box within(capk_box b, capk_box v)
{
    int y0 = b.y > v.y ? b.y : v.y, y1 = b.y + b.h < v.y + v.h ? b.y + b.h : v.y + v.h;
    b.y = y0;
    b.h = y1 > y0 ? y1 - y0 : 0;
    return b;
}

static void draw_rows(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box v = view(a), safe = capk_safe(a);
    int n = count(), rh = row_h(a), m = margin(a), px = px_big(a), sp = px_small(a);
    float *y0 = scroll_of();
    if (*y0 > (float)(n * rh - v.h)) *y0 = (float)(n * rh - v.h);
    if (*y0 < 0) *y0 = 0;
    for (int i = (int)(*y0 / (float)rh); i < n; i++) {
        row r;
        int y = v.y + i * rh - (int)lroundf(*y0);
        if (y >= v.y + v.h) break;
        get_row(i, &r);
        capk_box b = { safe.x, y, safe.w, rh }, seen = within(b, v);
        if (seen.h) capk_button(c, seen, 1, r.here ? p->line : p->bg, r.here ? p->line : p->bg, r.title);
        int x = b.x + m + r.indent * m, w = b.x + b.w - m - x, rw = *r.right ? text_w(sp, r.right) : 0;
        int ty = y + (rh - line_h(px) - (*r.under ? line_h(sp) : 0)) / 2;
        if (r.to > r.from) {                    /* what a search found, marked */
            char s[256];
            snprintf(s, sizeof s, "%.*s", r.from, r.title);
            int x0 = text_w(px, s);
            snprintf(s, sizeof s, "%.*s", r.to - r.from, r.title + r.from);
            int x1 = x0 + text_w(px, s);
            if (x0 < w) capk_rect(c, x + x0, ty, (x1 < w ? x1 : w) - x0, line_h(px), p->mark);
        }
        text_cut(c, px, x, ty, w - (rw ? rw + m : 0), p->ink, r.title);
        if (rw) text_at(c, sp, b.x + b.w - m - rw, ty + (line_h(px) - line_h(sp)) / 2, p->accent, r.right);
        if (*r.under) text_cut(c, sp, x, ty + line_h(px), w, p->dim, r.under);
        capk_rect(c, b.x + m, y + rh - capk_dp(a, 1), b.w - 2 * m, capk_dp(a, 1), p->line);
    }
}

/* ------------------------------------------------------------------ how it looks */

typedef struct { const char *name, *label[4]; int n, on; } choice;
enum { C_FONT, C_SIZE, C_MARGIN, C_PAPER, C_PAGES, C_COLORS, C_THEME, C_COPY };

static int choices(capk_app *a, choice *r, int *what)
{
    static char size[8];
    int n = 0;
    snprintf(size, sizeof size, "%d", look_of.size);
    if (now->pdf) {
        what[n] = C_PAGES;  r[n++] = (choice){ "PAGES", { "SCROLL", "SINGLE" }, 2, now->single };
        what[n] = C_COLORS; r[n++] = (choice){ "COLORS", { "NORMAL", "INVERT" }, 2, now->invert };
        what[n] = C_THEME;  r[n++] = (choice){ "THEME", { "AUTO", "LIGHT", "DARK" }, 3, a->theme };
    } else {
        int paper = look_of.sepia && a->theme != CAPK_DARK ? 2 : a->theme == CAPK_DARK ? 3 : a->theme;
        what[n] = C_FONT;   r[n++] = (choice){ "FONT", { "SERIF", "SANS" }, 2, look_of.sans };
        what[n] = C_SIZE;   r[n++] = (choice){ "SIZE", { "-", size, "+" }, 3, -1 };
        what[n] = C_MARGIN; r[n++] = (choice){ "MARGIN", { "NARROW", "MEDIUM", "WIDE" }, 3, look_of.margin };
        what[n] = C_PAPER;  r[n++] = (choice){ "PAPER", { "AUTO", "LIGHT", "SEPIA", "DARK" }, 4, paper };
    }
    if (is_copy(a, now->path)) {
        what[n] = C_COPY;
        r[n++] = (choice){ "COPY", { sure ? "TAP AGAIN TO DELETE" : "DELETE" }, 1, -1 };
    }
    return n;
}
static int look_rows_h(capk_app *a)
{
    choice r[6];
    int what[6];
    return (now ? choices(a, r, what) : 0) * capk_dp(a, 52) + capk_dp(a, 8);
}
static capk_box choice_box(capk_app *a, int r, int i, int n)
{
    capk_box s = capk_safe(a);
    int m = capk_dp(a, 8), left = capk_dp(a, 84);
    capk_box b = { s.x + left, bottom_bar(a).y + m + r * capk_dp(a, 52), s.w - left - m, capk_dp(a, 44) };
    return capk_cell(b, i, n, capk_dp(a, 4));
}

static void choose(capk_app *a, int what, int i)
{
    if (what != C_COPY) sure = 0;
    if (what == C_PAGES) now->single = i;
    else if (what == C_COLORS) now->invert = i;
    else if (what == C_THEME) capk_set_theme(a, i);
    else if (what == C_FONT) look_of.sans = i;
    else if (what == C_SIZE) look_of.size += i == 0 ? -1 : i == 2 ? 1 : 0;
    else if (what == C_MARGIN) look_of.margin = i;
    else if (what == C_PAPER) {
        look_of.sepia = i == 2;
        capk_set_theme(a, i == 3 ? CAPK_DARK : i == 0 ? CAPK_AUTO : CAPK_LIGHT);
    } else if (what == C_COPY) {
        if (sure) { delete_copy(a); return; }
        sure = 1;
    }
    LOGI("read: setting %d is %d", what, i);
    look_of.size = look_of.size < 12 ? 12 : look_of.size > 40 ? 40 : look_of.size;
    if (now->pdf) pdfview_mode(now->single, now->invert);
    library_changed();
    capk_redraw(a);
}

/* ------------------------------------------------------------------ drawing */

static void draw_choices(capk_app *a, capk_canvas *c, const palette *p)
{
    choice r[6];
    int what[6], n = choices(a, r, what), s = scale(a), x = capk_safe(a).x + margin(a);
    for (int k = 0; k < n; k++) {
        capk_box f = choice_box(a, k, 0, r[k].n);
        capk_text(c, x, f.y + (f.h - 7 * s * 3 / 4) / 2, s * 3 / 4 > 0 ? s * 3 / 4 : 1, p->dim, r[k].name);
        for (int i = 0; i < r[k].n; i++) {
            capk_box b = choice_box(a, k, i, r[k].n);
            int on = r[k].on == i, ts = capk_text_fit(s, 1, b.w - capk_dp(a, 4), r[k].label[i]);
            capk_button(c, b, ts, on ? p->accent : p->key, on ? p->on_accent : p->ink, r[k].label[i]);
        }
    }
}

static void fit_button(capk_app *a, capk_canvas *c, capk_box b, uint32_t bg, uint32_t fg, const char *s)
{
    capk_button(c, b, capk_text_fit(scale(a), 1, b.w - capk_dp(a, 6), s), bg, fg, s);
}

static int at_permille(void)
{
    int n = pdfview_pages();
    if (!now->pdf) return epubview_permille();
    return n > 1 ? pdfview_place().a * 1000 / (n - 1) : 0;
}
static int slider_page(int permille) { int n = pdfview_pages(); return n > 1 ? (permille * (n - 1) + 500) / 1000 : 0; }

static void draw_bars(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box t = top_bar(a), b = bottom_bar(a), safe = capk_safe(a);
    int m = margin(a), px = px_small(a);
    capk_rect(c, t.x, t.y, t.w, t.h, p->bar);
    fit_button(a, c, top_button(a, 0, 0, 92), p->key, p->ink, "LIBRARY");
    text_cut(c, px, safe.x + m, t.h - capk_dp(a, 28), safe.w - 2 * m, p->ink, now->title);
    if (broken()) return;
    int on = marked_here() >= 0;
    fit_button(a, c, top_button(a, 1, 0, 84), on ? p->accent : p->key, on ? p->on_accent : p->ink, on ? "MARKED" : "MARK");
    if (can_find(a)) fit_button(a, c, top_button(a, 1, 1, 84), p->key, p->ink, "SEARCH");
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    if (panel == LOOK) { draw_choices(a, c, p); return; }
    capk_box r = slider_box(a);
    int v = slider >= 0 ? slider : at_permille(), w = track_w(a), thick = capk_dp(a, 4), y = r.y + r.h / 2;
    char label[32];
    if (now->pdf) snprintf(label, sizeof label, "%d / %d", (slider >= 0 ? slider_page(v) : pdfview_place().a) + 1, pdfview_pages());
    else snprintf(label, sizeof label, "%d%%", v / 10);
    capk_rect(c, r.x, y - thick / 2, w, thick, p->key);
    capk_rect(c, r.x, y - thick / 2, w * v / 1000, thick, p->accent);
    capk_circle(c, r.x + w * v / 1000, y, capk_dp(a, 9), p->accent);
    text_at(c, px, r.x + r.w - text_w(px, label), y - line_h(px) / 2, p->ink, label);
    fit_button(a, c, button(a, 0, 2), p->key, p->ink, now->pdf ? "BOOKMARKS" : "CONTENTS");
    fit_button(a, c, button(a, 1, 2), p->key, p->ink, "SETTINGS");
}

static void draw_book(capk_app *a, capk_canvas *c, const palette *p)
{
    int px = px_small(a), busy = moving || slide != 0;
    const char *why = broken();
    if (why) {
        char s[200];
        capk_box b = capk_inset(capk_safe(a), margin(a) * 2);
        snprintf(s, sizeof s, "This book does not open: %s.", why);
        b.y += b.h / 3;
        if (ui) capk_font_wrap(c, ui, b, px_big(a), p->ink, s, NULL, NULL);
        else capk_text_wrap(c, b, scale(a), p->ink, s, NULL, NULL);
        bars = 1;
        panel = NONE;
        return;
    }
    if (now->pdf) {
        pdfview_draw(a, c, pdf_box(a), p, slide, busy);
        return;
    }
    capk_box b = text_box(a), safe = capk_safe(a);
    inks k = { p->ink, p->dim, p->link, p->mark };
    epubview_look(look_of.sans ? &sans : &serif, capk_dp(a, (float)look_of.size), a->dpi, b.w, b.h);
    epubview_draw(a, c, b.x, b.y, &k, p->dim, slide, a->width);
    char right[48];
    int pages, i = epubview_page(&pages), in = epubview_contents(), y = safe.y + safe.h - footer_h(a) + (footer_h(a) - line_h(px)) / 2;
    if (i < 0) return;
    snprintf(right, sizeof right, "%d / %d   %d%%", i + 1, pages, epubview_permille() / 10);
    int w = text_w(px, right);
    text_at(c, px, b.x + b.w - w, y, p->dim, right);
    if (in >= 0) text_cut(c, px, b.x, y, b.w - w - margin(a), p->dim, epubview_book()->toc[in].title);
}

static void draw_lists(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box t = top_bar(a), b = bottom_bar(a), v = view(a), safe = capk_safe(a);
    int s = scale(a), m = margin(a), px = px_big(a), n = count(), more = 0;
    char text[200];
    draw_rows(a, c, p);
    capk_rect(c, t.x, t.y, t.w, t.h, p->bar);
    capk_rect(c, b.x, b.y, b.w, b.h, p->bar);
    int ty = a->safe_top + (bar_h(a) - line_h(px)) / 2;
    if (!in_book()) {
        int dir = kept.screen == FOLDERS;
        if (dir) snprintf(text, sizeof text, "%.190s", kept.dir[sizeof STORAGE - 1] ? kept.dir + sizeof STORAGE : "Folders");
        else if (!n && library_scanning()) snprintf(text, sizeof text, "Looking for books");
        else snprintf(text, sizeof text, "%d book%s", n, n == 1 ? "" : "s");
        text_cut(c, px, safe.x + m, ty, theme_box(a).x - safe.x - 2 * m, p->ink, text);
        capk_theme_button(c, a, theme_box(a), s, p->key, p->ink);
        if (!allowed) {
            fit_button(a, c, button(a, 0, 2), p->key, p->ink, dir ? "LIBRARY" : "FOLDERS");
            fit_button(a, c, button(a, 1, 2), p->accent, p->on_accent, "ALLOW FILES");
        } else {
            fit_button(a, c, button(a, 0, 1), p->key, p->ink, dir ? "LIBRARY" : "FOLDERS");
        }
        if (!n && !library_scanning()) {
            capk_box w = capk_inset(v, 2 * m);
            const char *say = allowed ? "No PDF or EPUB books were found on this phone."
                : "To show the books on this phone, the reader needs access to all files: tap ALLOW FILES and turn it "
                  "on. Without it, open a book from another app, such as Files.";
            w.y += w.h / 4;
            if (ui) capk_font_wrap(c, ui, w, px, p->dim, say, NULL, NULL);
            else capk_text_wrap(c, w, s, p->dim, say, NULL, NULL);
        }
        return;
    }
    fit_button(a, c, top_button(a, 0, 0, 72), p->key, p->ink, "BACK");
    int x = top_button(a, 0, 1, 72).x + m / 2;
    const char *none = NULL;
    if (panel == FIND) {
        const pdf_hit *ph;
        const epub_hit *eh;
        capk_box go_box = top_button(a, 1, 0, 60);
        if (now->pdf) pdfview_hits(&ph, &more); else epubview_hits(&eh, &more);
        int qw = text_w(px, query), w = go_box.x - x - m;
        char shown[sizeof query];
        snprintf(shown, sizeof shown, "%s", query);
        const char *q = shown;
        while (qw > w && *q) { capk_utf8_next(&q); qw = text_w(px, q); }       /* its end, if it is long */
        if (*query) text_at(c, px, x, ty, p->ink, q);
        else text_at(c, px, x + capk_dp(a, 4), ty, p->dim, "Find in the book");
        if (!asked) capk_rect(c, x + qw, ty, capk_dp(a, 2), line_h(px), p->accent);
        capk_rect(c, x, ty + line_h(px) + capk_dp(a, 2), w, capk_dp(a, 1), p->dim);
        fit_button(a, c, go_box, *query ? p->accent : p->key, *query ? p->on_accent : p->ink, "FIND");
        if (asked && !n) none = more ? "SEARCHING" : "NOTHING FOUND";
    } else {
        text_at(c, px, x, ty, p->ink, panel == CONTENTS ? "Contents" : "Bookmarks");
        if (!n) none = panel == CONTENTS ? "THIS BOOK LISTS NO CONTENTS" : "NO BOOKMARKS YET";
        if (!now->pdf) {
            for (int i = 0; i < 2; i++) {
                int on = panel == (i ? MARKS : CONTENTS);
                fit_button(a, c, button(a, i, 2), on ? p->accent : p->key, on ? p->on_accent : p->ink, i ? "BOOKMARKS" : "CHAPTERS");
            }
        }
    }
    if (none) capk_text_center(c, v, s, p->dim, none);
}

/* pages sliding and lists flying on, a frame further */
static void move_on(capk_app *a)
{
    if (!moving) return;
    if (slide != 0 || slide_to != 0) {
        float k = 1 - expf(-a->dt * 16);
        slide += (slide_to - slide) * k;
        if (fabsf(slide_to - slide) < 3) {
            int by = slide_to < 0 ? 1 : slide_to > 0 ? -1 : 0;
            slide = slide_to = 0;
            stop(a);
            if (by) turn(a, by);
        }
        return;
    }
    float slow = expf(-a->dt * 3);
    if (listing()) *scroll_of() -= fling_y * a->dt;
    else if (in_book() && now->pdf) pdfview_scroll(fling_x * a->dt, fling_y * a->dt, &(float){ 0 }, &(float){ 0 });
    fling_x *= slow;
    fling_y *= slow;
    if (fabsf(fling_x) + fabsf(fling_y) < (float)capk_dp(a, 30)) { stop(a); capk_redraw(a); }
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = colors(a);
    move_on(a);
    /* around a PDF's pages it is darker than the paper, or lighter than the inverted one */
    capk_clear(c, !in_book() || !now->pdf || listing() || broken() ? p->bg : now->invert ? dark.bar : p->line);
    if (listing()) { draw_lists(a, c, p); return; }
    draw_book(a, c, p);
    note_place();
    if (bars || panel == LOOK) draw_bars(a, c, p);
}

/* ------------------------------------------------------------------ touch */

static void show_bars(capk_app *a, int on) { bars = on; panel = NONE; sure = 0; capk_redraw(a); }

/* a tap on the page: a side turns it, the middle shows the bars */
static void tap_page(capk_app *a, float x, float y)
{
    char url[1024];
    if (broken()) return;
    if (bars || panel == LOOK) { show_bars(a, 0); return; }
    if (reads_epub()) {
        capk_box b = text_box(a);
        place from = epubview_place();
        int k = epubview_tap((int)x - b.x, (int)y - b.y, capk_dp(a, 8), url, sizeof url);
        if (k == 1) {
            if (nbefore == 16) memmove(before_link, before_link + 1, (size_t)--nbefore * sizeof *before_link);
            before_link[nbefore++] = from;
            LOGI("read: followed a link to chapter %d", epubview_place().a + 1);
            capk_redraw(a);
        } else if (k == 2 && capk_open_url(a, url)) {
            capk_toast(a, "No app opens that link");
        }
        if (k) return;
    }
    int sides = !now->pdf || now->single;
    if (now->pdf) pdfview_grab();
    if (sides && x < (float)a->width * 0.28f) turn(a, -1);
    else if (sides && x > (float)a->width * 0.72f) turn(a, 1);
    else show_bars(a, 1);
}

static int on_tap(int fd, int events, void *data)               /* no second tap came */
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n && in_book() && now->pdf && !listing())
        tap_page(app, (float)tap_x, (float)tap_y);
    return 1;
}

static void wait_tap(int ms)
{
    struct itimerspec it = { { 0, 0 }, { 0, (long)ms * 1000000 } };
    timerfd_settime(tap_fd, 0, &it, NULL);
}

static void tap_pdf(capk_app *a, float x, float y)
{
    struct itimerspec left;
    int near = abs((int)x - tap_x) < capk_dp(a, 40) && abs((int)y - tap_y) < capk_dp(a, 40);
    timerfd_gettime(tap_fd, &left);
    if (left.it_value.tv_nsec && near) {
        wait_tap(0);
        pdfview_zoom(pdfview_zoomed() > 1.2f ? 0.01f : 2.5f, x, y);
        capk_redraw(a);
        return;
    }
    int side = now->single && pdfview_zoomed() < 1.01f && (x < (float)a->width * 0.28f || x > (float)a->width * 0.72f);
    if (bars || panel == LOOK || side || tap_fd < 0) { tap_page(a, x, y); return; }
    tap_x = (int)x;
    tap_y = (int)y;
    wait_tap(280);
}

static void press_library(capk_app *a, float x, float y)        /* the bars, of both list screens */
{
    int n = allowed ? 1 : 2;
    if (capk_inside(theme_box(a), x, y)) capk_set_theme(a, a->theme + 1);
    else if (capk_inside(button(a, 0, n), x, y)) {
        stop(a);
        if (kept.screen == FOLDERS) { kept.screen = LIBRARY; capk_redraw(a); }
        else browse(a, kept.dir);
    } else if (n == 2 && capk_inside(button(a, 1, n), x, y)) {
        capk_all_files(a, 1);
    }
}

static void press_panel(capk_app *a, float x, float y)
{
    if (capk_inside(top_button(a, 0, 0, 72), x, y)) { set_panel(a, NONE); bars = 1; }
    else if (panel == FIND && capk_inside(top_button(a, 1, 0, 60), x, y)) find(a);
    else if (panel == FIND && y < (float)top_bar(a).h) capk_keyboard(a, 1, on_text);
    else if (panel != FIND && !now->pdf && capk_inside(button(a, 0, 2), x, y)) set_panel(a, CONTENTS);
    else if (panel != FIND && !now->pdf && capk_inside(button(a, 1, 2), x, y)) set_panel(a, MARKS);
}

/* a press on a book's bars: 1 if it is the slider that a finger now holds */
static int press_bars(capk_app *a, float x, float y)
{
    if (y < (float)top_bar(a).h) {
        if (capk_inside(top_button(a, 0, 0, 92), x, y)) close_book(a);
        else if (broken()) return 0;
        else if (capk_inside(top_button(a, 1, 0, 84), x, y)) toggle_mark(a);
        else if (can_find(a) && capk_inside(top_button(a, 1, 1, 84), x, y)) {
            set_panel(a, FIND);
            if (!asked) capk_keyboard(a, 1, on_text);
        }
        return 0;
    }
    if (broken()) return 0;
    if (panel == LOOK) {
        choice r[6];
        int what[6], n = choices(a, r, what);
        for (int k = 0; k < n; k++)
            for (int i = 0; i < r[k].n; i++)
                if (capk_inside(choice_box(a, k, i, r[k].n), x, y)) { choose(a, what[k], i); return 0; }
        return 0;
    }
    if (capk_inside(button(a, 0, 2), x, y)) set_panel(a, now->pdf ? MARKS : CONTENTS);
    else if (capk_inside(button(a, 1, 2), x, y)) set_panel(a, LOOK);
    else if (capk_inside(slider_box(a), x, y)) return 1;
    return 0;
}

static void move_slider(capk_app *a, float x)
{
    float v = (x - (float)slider_box(a).x) * 1000 / (float)track_w(a);
    slider = v < 0 ? 0 : v > 1000 ? 1000 : (int)v;
    capk_redraw(a);
}

/* A finger moves over a page that is zoomed, and shown by itself: the page moves until its edge,
   then what is left of the way slides it out, or counts as a pull to the page above or below. */
static void move_zoomed(float dx, float dy)
{
    float x, y;
    if (slide != 0) {                           /* first back to where the slide began */
        float was = slide;
        slide += dx;
        dx = was * slide < 0 ? slide : 0;
        if (dx != 0) slide = 0;
    }
    pdfview_scroll(dx, dy, &x, &y);
    if (slide == 0 && fabsf(x) > 0.5f) slide = can_turn(x < 0 ? 1 : -1) ? x : x / 4;
    pulled = fabsf(y) > 0.5f && fabsf(y - dy) < 1 ? pulled + y : fabsf(dy) > 0.5f ? -1e6f : pulled;
}

static float span(const AInputEvent *e)
{
    return hypotf(AMotionEvent_getX(e, 0) - AMotionEvent_getX(e, 1), AMotionEvent_getY(e, 0) - AMotionEvent_getY(e, 1));
}

static int touch(capk_app *a, const AInputEvent *e)
{
    enum { NOTHING, LIST, PAGE, SLIDER };
    static int on, moved, pinched, lock;        /* lock: goes only down (1) or across (2) */
    static float x0, y0, lx, ly, vx, vy, wide;
    static int64_t t0;
    int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    int two = AMotionEvent_getPointerCount(e) > 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    int64_t t = AMotionEvent_getEventTime(e);
    int paged = in_book() && (!now->pdf || now->single), zoomed = paged && now->pdf && pdfview_zoomed() >= 1.01f;

    switch (action) {
    case AMOTION_EVENT_ACTION_SCROLL: {                 /* a mouse wheel */
        float by = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0);
        if (listing()) *scroll_of() -= by * (float)capk_dp(a, 64);
        else if (paged && !zoomed) turn(a, by < 0 ? 1 : -1);
        else {
            float past_x, past_y, way = by * (float)capk_dp(a, 64);
            pdfview_grab();
            pdfview_scroll(0, way, &past_x, &past_y);
            if (way != 0 && fabsf(past_y - way) < 1) turn(a, by < 0 ? 1 : -1);
        }
        capk_redraw(a);
        break;
    }
    case AMOTION_EVENT_ACTION_DOWN:
        if (slide != 0 && moving) {                     /* finish the turn under way first */
            int by = slide_to < 0 ? 1 : slide_to > 0 ? -1 : 0;
            stop(a);
            slide_to = 0;
            if (by) turn(a, by);
        }
        moved = moving;                                 /* a finger that stops a list taps nothing */
        stop(a);
        on = NOTHING;
        pinched = lock = 0;
        pulled = 0;
        if (in_book() && now->pdf) pdfview_grab();
        x0 = lx = x;
        y0 = ly = y;
        vx = vy = 0;
        t0 = t;
        if (listing()) {
            if (capk_inside(view(a), x, y)) on = LIST;
            else if (in_book()) press_panel(a, x, y);
            else press_library(a, x, y);
        } else if ((bars || panel == LOOK) && (y < (float)top_bar(a).h || y >= (float)bottom_bar(a).y)) {
            if (press_bars(a, x, y)) { on = SLIDER; move_slider(a, x); }
        } else {
            on = PAGE;
        }
        break;
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
        if (on == PAGE && now->pdf && two) { pinched = moved = 1; slide = 0; wide = span(e); }
        break;
    case AMOTION_EVENT_ACTION_MOVE: {
        if (on == SLIDER) { move_slider(a, x); break; }
        if (!on) break;
        if (pinched) {
            if (two) {
                float s = span(e), mx = (x + AMotionEvent_getX(e, 1)) / 2, my = (y + AMotionEvent_getY(e, 1)) / 2;
                if (wide > 10 && s > 10) pdfview_zoom(s / wide, mx, my);
                wide = s;
                capk_redraw(a);
            }
            break;
        }
        if (!moved && hypotf(x - x0, y - y0) < (float)capk_dp(a, 8)) break;
        if (!moved) {
            float across = fabsf(x - x0), down = fabsf(y - y0);
            lock = down > 2 * across ? 1 : across > 2 * down ? 2 : 0;       /* lines are read straight */
            lx = x; ly = y; x0 = x;             /* no jump by the way it took to see that it moves */
        }
        moved = 1;
        float dt = (float)(t - t0) / 1e9f;
        if (dt > 0.001f) {
            vx = vx * 0.4f + (x - lx) / dt * 0.6f;
            vy = vy * 0.4f + (y - ly) / dt * 0.6f;
        }
        if (on == LIST) *scroll_of() -= y - ly;
        else if (zoomed) move_zoomed(lock == 1 ? 0 : x - lx, lock == 2 ? 0 : y - ly);
        else if (!paged) pdfview_scroll(lock == 1 ? 0 : x - lx, lock == 2 ? 0 : y - ly, &(float){ 0 }, &(float){ 0 });
        else if (!broken()) slide = can_turn(x < x0 ? 1 : -1) ? x - x0 : (x - x0) / 4;
        lx = x;
        ly = y;
        t0 = t;
        capk_redraw(a);
        break;
    }
    case AMOTION_EVENT_ACTION_POINTER_UP:
        break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_CANCEL: {
        int was = on;
        on = NOTHING;
        if (was == SLIDER) {
            int v = slider;
            slider = -1;
            place to = { slider_page(v), 0 };
            if (action == AMOTION_EVENT_ACTION_CANCEL) ;
            else if (now->pdf) pdfview_go(to);
            else epubview_go_permille(v);
            LOGI("read: the slider went to %d", now->pdf ? to.a + 1 : v);
            capk_redraw(a);
        } else if (!moved && action == AMOTION_EVENT_ACTION_UP && was == LIST) {
            pick(a, (int)((y - (float)view(a).y + *scroll_of()) / (float)row_h(a)));
        } else if (!moved && action == AMOTION_EVENT_ACTION_UP && was == PAGE) {
            if (now->pdf) tap_pdf(a, x, y);
            else tap_page(a, x, y);
        } else if (was && moved && !pinched) {
            float quick = (float)capk_dp(a, 300);
            if (t - t0 > 80000000) vx = vy = 0;         /* it stood still before it let go */
            if (lock == 1) vx = 0;
            if (lock == 2) vy = 0;
            if (was == PAGE && zoomed && fabsf(pulled) < 1e5f && fabsf(pulled) > (float)capk_dp(a, 48)) {
                turn(a, pulled < 0 ? 1 : -1);           /* it was at the edge already, and pulled on */
            } else if (was == PAGE && paged && (!zoomed || slide != 0)) {
                int by = slide < 0 ? 1 : -1;
                int flung = fabsf(vx) > quick && (vx < 0) == (slide < 0) && (!zoomed || fabsf(slide) > (float)a->width / 10);
                int go_on = fabsf(slide) > (float)a->width / 4 || flung;
                slide_to = go_on && slide != 0 && can_turn(by) ? (float)(-by * a->width) : 0;
                moving = slide != 0;
                bars = 0;
            } else if (fabsf(vx) + fabsf(vy) > quick) {
                fling_x = vx;
                fling_y = vy;
                moving = 1;
            }
            if (moving) capk_animate(a, 1);
        }
        capk_redraw(a);
        break;
    }
    }
    return 1;
}

/* ------------------------------------------------------------------ keys */

static int back(capk_app *a)                    /* 1 if there was something to go back from */
{
    if (a->keyboard_up) { capk_keyboard(a, 0, NULL); capk_redraw(a); }
    else if (in_book() && panel) { int p = panel; set_panel(a, NONE); bars = p != LOOK; }
    else if (in_book() && bars && !broken()) show_bars(a, 0);
    else if (in_book() && nbefore) { epubview_go(before_link[--nbefore], 0); capk_redraw(a); }
    else if (in_book()) close_book(a);
    else if (kept.screen == FOLDERS) up(a);
    else return 0;
    return 1;
}

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
    if (code == AKEYCODE_BACK) {
        if (!in_book() && kept.screen == LIBRARY && !a->keyboard_up) return 0;
        return action == AKEY_EVENT_ACTION_UP ? back(a) : 1;
    }
    if (action != AKEY_EVENT_ACTION_DOWN || !in_book()) return 0;
    if (panel == FIND) {
        if (code == AKEYCODE_DEL) { erase(a); return 1; }
        if (code == AKEYCODE_ENTER || code == AKEYCODE_NUMPAD_ENTER) { find(a); return 1; }
        int ch = capk_key_char(a, e);
        char u[2] = { (char)ch, 0 };
        if (ch < 32 || ch > 126) return 0;
        on_text(a, u);
        return 1;
    }
    if (listing()) return 0;
    if (now->pdf) pdfview_grab();
    if (code == AKEYCODE_DPAD_RIGHT || code == AKEYCODE_PAGE_DOWN || code == AKEYCODE_SPACE) turn(a, 1);
    else if (code == AKEYCODE_DPAD_LEFT || code == AKEYCODE_PAGE_UP) turn(a, -1);
    else return 0;
    return 1;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    return touch(a, e);
}

/* ------------------------------------------------------------------ starting */

static void on_life(int resumed)
{
    if (!resumed) { note_place(); library_save(app); return; }
    allowed = capk_all_files(app, 0);           /* perhaps back from Settings */
    library_scan(app, capk_redraw);
    if (kept.screen == FOLDERS) browse(app, kept.dir);
    capk_redraw(app);
}

static void load_fonts(void)
{
    for (int i = 0; i < 4; i++) {
        serif.text[i] = capk_font_system_style("serif", i & BOLD, i & ITALIC);
        sans.text[i] = capk_font_system_style("sans-serif", i & BOLD, i & ITALIC);
    }
    if (!serif.text[0]) serif = sans;
    serif.mono = sans.mono = capk_font_system("monospace");
    ui = sans.text[0];
}

void app_init(capk_app *a)
{
    static int loaded;
    char name[256];
    app = a;
    if (!loaded) {                              /* once per process; activities come and go */
        loaded = 1;
        load_fonts();
        library_load(a);
        tap_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (tap_fd >= 0)
            ALooper_addFd(ALooper_forThread(), tap_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_tap, NULL);
    } else if (now) {                           /* a second activity: one book at a time */
        close_book(a);
    }
    int restored = capk_keep(a, &kept, sizeof kept);
    capk_on_lifecycle(on_life);
    allowed = capk_all_files(a, 0);
    int fd = restored ? -1 : capk_opened_file(a, name, sizeof name);
    if (fd >= 0) open_given(a, fd, name);
    else if (fd == -2) capk_toast(a, "That file could not be opened");
    else if (kept.screen == READING && *kept.path) open_book(a, kept.path);
}
