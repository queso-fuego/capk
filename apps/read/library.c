#include "library.h"
#include "epub.h"
#include <android/looper.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define FILE_NAME "library.txt"
#define MAX_FOUND 20000                 /* books */
#define MAX_DEPTH 24                    /* folders in folders */

book **books;
int nbooks;
settings look_of = { 0, 18, 1, 0 };

static int dirty, save_fd = -1;
static capk_app *app;

int is_book(const char *name)
{
    const char *dot = strrchr(name, '.');
    return !dot ? 0 : !strcasecmp(dot, ".epub") ? 1 : !strcasecmp(dot, ".pdf") ? 2 : 0;
}

int place_before(place x, place y) { return x.a != y.a ? x.a < y.a : x.b < y.b; }

static const char *last_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* the file's name without its folder and ending, malloc'd */
static char *name_of(const char *path)
{
    const char *s = last_name(path);
    const char *dot = strrchr(s, '.');
    char *d = strndup(s, dot && dot > s ? (size_t)(dot - s) : strlen(s));
    for (char *p = d; p && *p; p++) if (*p == '_') *p = ' ';
    return d;
}

static void free_book(book *b)
{
    if (!b) return;
    free(b->path); free(b->title); free(b->author); free(b->marks);
    free(b);
}

static book *find_path(const char *path)
{
    for (int i = 0; i < nbooks; i++) if (!strcmp(books[i]->path, path)) return books[i];
    return NULL;
}

static book *add_book(const char *path, int pdf)
{
    book *b = calloc(1, sizeof *b), **more = realloc(books, (size_t)(nbooks + 1) * sizeof *more);
    if (more) books = more;
    if (b) { b->path = strdup(path); b->title = name_of(path); b->author = strdup(""); }
    if (!b || !more || !b->path || !b->title || !b->author) { free_book(b); return NULL; }
    b->pdf = pdf;
    books[nbooks++] = b;
    return b;
}

book *library_book(const char *path, int64_t size, int pdf)
{
    book *b = find_path(path);
    if (!b) b = add_book(path, pdf);
    if (b) { b->size = size; b->here = 1; b->pdf = pdf; }
    return b;
}

static int by_use(const void *x, const void *y)        /* those whose file is gone (a card taken out) last */
{
    const book *a = *(book *const *)x, *b = *(book *const *)y;
    if (a->here != b->here) return b->here - a->here;
    if (a->read != b->read) return a->read < b->read ? 1 : -1;
    int c = strcasecmp(a->title, b->title);
    return c ? c : strcmp(a->path, b->path);
}
void library_sort(void) { if (nbooks) qsort(books, (size_t)nbooks, sizeof *books, by_use); }

/* ------------------------------------------------------------------ marks */

void library_mark(book *b, place at, const char *text)
{
    mark *more = realloc(b->marks, (size_t)(b->nmarks + 1) * sizeof *more);
    if (!more) return;
    b->marks = more;
    int i = b->nmarks++;
    for (; i > 0 && place_before(at, b->marks[i - 1].at); i--) b->marks[i] = b->marks[i - 1];
    mark *m = &b->marks[i];
    m->at = at;
    size_t n = strcspn(text, "\n");
    if (n >= sizeof m->text) {
        n = sizeof m->text - 1;
        while (n && ((unsigned char)text[n] & 0xc0) == 0x80) n--;       /* not inside a character */
    }
    memcpy(m->text, text, n);
    m->text[n] = 0;
    library_changed();
}

void library_unmark(book *b, int i)
{
    memmove(b->marks + i, b->marks + i + 1, (size_t)(--b->nmarks - i) * sizeof *b->marks);
    library_changed();
}

void library_forget(book *b)
{
    b->read = 0;
    b->nmarks = b->permille = 0;
    b->at = (place){ 0, 0 };
    b->here = 0;
    library_sort();
    library_changed();
}

/* ------------------------------------------------------------------ library.txt */

/* Lines, each a word and what goes with it:
     capk-read 1
     look SANS SIZE MARGIN SEPIA
     book PDF SIZE READ PATH            then, of that book:
     title TEXT / author TEXT
     at A B PERMILLE SINGLE INVERT ZOOM ACROSS
     mark A B TEXT
   Only books that were read are in it. A path with a line break in it is not kept. */
typedef struct { char *d; size_t n, cap; int failed; } text;
__attribute__((format(printf, 2, 3)))
static void line(text *t, const char *fmt, ...)
{
    char s[2 * PATH];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s - 1, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof s - 1) return;
    for (int i = 0; i < n; i++) if (s[i] == '\n' || s[i] == '\r') s[i] = ' ';
    s[n++] = '\n';
    if (t->n + (size_t)n > t->cap) {
        char *more = realloc(t->d, t->cap = 2 * t->cap + sizeof s);
        if (!more) { t->failed = 1; t->cap = t->n; return; }
        t->d = more;
    }
    memcpy(t->d + t->n, s, (size_t)n);
    t->n += (size_t)n;
}

void library_save(capk_app *a)
{
    if (!dirty) return;
    text t = { 0 };
    int n = 0;
    line(&t, "capk-read 1");
    line(&t, "look %d %d %d %d", look_of.sans, look_of.size, look_of.margin, look_of.sepia);
    for (int i = 0; i < nbooks; i++) {
        const book *b = books[i];
        if (!b->read || strchr(b->path, '\n')) continue;
        line(&t, "book %d %lld %lld %s", b->pdf, (long long)b->size, (long long)b->read, b->path);
        line(&t, "title %s", b->title);
        line(&t, "author %s", b->author);
        line(&t, "at %d %d %d %d %d %d %d", b->at.a, b->at.b, b->permille, b->single, b->invert, b->zoom, b->across);
        for (int k = 0; k < b->nmarks; k++)
            line(&t, "mark %d %d %s", b->marks[k].at.a, b->marks[k].at.b, b->marks[k].text);
        n++;
    }
    if (!t.failed && capk_save(a, FILE_NAME, t.d, t.n) == 0) { dirty = 0; LOGI("read: saved %d books", n); }
    else capk_toast(a, "Your place could not be saved");
    free(t.d);
}

static void set_text(char **to, const char *s)
{
    char *d = *s ? strdup(s) : NULL;
    if (d) { free(*to); *to = d; }
}

void library_name(book *b, const char *title, const char *author)
{
    set_text(&b->title, title);
    set_text(&b->author, author);
}

void library_load(capk_app *a)
{
    app = a;
    size_t size;
    char *d = capk_load(a, FILE_NAME, &size);
    if (!d) return;
    int lines = 0, odd = strncmp(d, "capk-read 1\n", 12) != 0;
    book *b = NULL;
    for (char *s = d, *next; *s && !odd; s = next) {
        next = s + strcspn(s, "\n");
        if (*next) *next++ = 0;
        long long bytes, when;
        int pdf, at = 0;
        place p;
        settings l;
        if (!lines++) continue;
        if (sscanf(s, "look %d %d %d %d", &l.sans, &l.size, &l.margin, &l.sepia) == 4) {
            if (l.size >= 10 && l.size <= 48 && l.margin >= 0 && l.margin <= 2) look_of = l;
        } else if (sscanf(s, "book %d %lld %lld %n", &pdf, &bytes, &when, &at) == 3 && at && s[at] == '/') {
            b = find_path(s + at);
            if (!b) b = add_book(s + at, pdf != 0);
            if (b) { b->size = bytes; b->read = when; b->here = access(b->path, R_OK) == 0; }
        } else if (b && !strncmp(s, "title ", 6)) {
            set_text(&b->title, s + 6);
        } else if (b && !strncmp(s, "author ", 7)) {
            set_text(&b->author, s + 7);
        } else if (b && !strncmp(s, "at ", 3)) {
            if (sscanf(s, "at %d %d %d %d %d %d %d", &b->at.a, &b->at.b, &b->permille, &b->single, &b->invert, &b->zoom,
                       &b->across) < 3 ||
                b->at.a < 0 || b->at.b < 0) b->at = (place){ 0, 0 };
            if (b->permille < 0 || b->permille > 1000) b->permille = 0;
        } else if (b && sscanf(s, "mark %d %d %n", &p.a, &p.b, &at) >= 2 && at && p.a >= 0 && p.b >= 0) {
            library_mark(b, p, s + at);
        }
    }
    if (odd) {                                  /* not as this app writes it: keep it aside */
        LOGE("read: " FILE_NAME " is damaged; a copy is in library.bad");
        capk_save(a, "library.bad", d, size);
    }
    free(d);
    dirty = 0;
    library_sort();
    LOGI("read: %d books remembered", nbooks);
}

static int on_save(int fd, int events, void *data)
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n) library_save(app);
    return 1;
}

void library_changed(void)              /* saved once nothing changes for two seconds */
{
    dirty = 1;
    if (save_fd < 0) {
        save_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (save_fd < 0) return;
        ALooper_addFd(ALooper_forThread(), save_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_save, NULL);
    }
    struct itimerspec it = { { 0, 0 }, { 2, 0 } };
    timerfd_settime(save_fd, 0, &it, NULL);
}

/* ------------------------------------------------------------------ looking for books */

typedef struct { char *path, *title, *author; int64_t size; int pdf; } found;
typedef struct { found *f; int n, cap, folders, ms; } search;
static int scan_pipe[2] = { -1, -1 }, scanning;
static void (*on_change)(capk_app *a);

static int64_t file_size(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int64_t n = lseek(fd, 0, SEEK_END);
    close(fd);
    return n;
}

static void look_in(search *s, char *path, size_t len, int depth)
{
    DIR *d = opendir(path);
    if (!d) return;
    s->folders++;
    for (struct dirent *de; (de = readdir(d)) && s->n < MAX_FOUND; ) {
        size_t n = strlen(de->d_name);
        if (de->d_name[0] == '.' || len + n + 2 > PATH) continue;
        if (depth == 0 && !strcmp(de->d_name, "Android")) continue;     /* the apps' own files */
        path[len] = '/';
        memcpy(path + len + 1, de->d_name, n + 1);
        int kind = is_book(de->d_name);
        if (de->d_type == DT_DIR || (de->d_type == DT_UNKNOWN && !kind)) {
            if (depth < MAX_DEPTH) look_in(s, path, len + 1 + n, depth + 1);
        } else if (kind) {
            int64_t size = file_size(path);
            if (size > 0 && s->n == s->cap) {
                found *more = realloc(s->f, (size_t)(s->cap = 2 * s->cap + 64) * sizeof *more);
                if (!more) break;
                s->f = more;
            }
            if (size > 0) s->f[s->n++] = (found){ strdup(path), NULL, NULL, size, kind == 2 };
        }
    }
    path[len] = 0;
    closedir(d);
}

static void *scan_work(void *arg)
{
    search *s = arg;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    char path[PATH] = STORAGE, err[100];
    look_in(s, path, strlen(path), 0);
    for (int i = 0; i < s->n; i++) {            /* an EPUB's title and author; a PDF's are rarely right */
        if (s->f[i].pdf || !s->f[i].path) continue;
        epub *e = epub_open(s->f[i].path, err, sizeof err);
        if (!e) continue;
        s->f[i].title = strdup(e->title);
        s->f[i].author = strdup(e->author);
        epub_close(e);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    s->ms = (int)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
    if (write(scan_pipe[1], &s, sizeof s) != (ssize_t)sizeof s) LOGE("read: cannot hand back the books found");
    return NULL;
}

static void take(const found *f)
{
    book *b = find_path(f->path);
    for (int i = 0; i < nbooks && !b; i++)      /* one that was moved */
        if (!books[i]->here && books[i]->size == f->size && !strcmp(last_name(books[i]->path), last_name(f->path))) {
            char *path = strdup(f->path);
            if (!path) return;
            b = books[i];
            LOGI("read: %s is now %s", b->path, path);
            free(b->path);
            b->path = path;
            library_changed();
        }
    if (!b && !(b = add_book(f->path, f->pdf))) return;
    b->here = 1;
    b->size = f->size;
    b->pdf = f->pdf;
    if (f->title && f->author) library_name(b, f->title, f->author);
}

static int on_scan(int fd, int events, void *data)
{
    (void)events; (void)data;
    search *s;
    while (read(fd, &s, sizeof s) == (ssize_t)sizeof s) {
        scanning = 0;
        for (int i = 0; i < nbooks; i++) books[i]->here = books[i]->read && access(books[i]->path, R_OK) == 0;
        for (int i = 0; i < s->n; i++) {
            if (s->f[i].path) take(&s->f[i]);
            free(s->f[i].path); free(s->f[i].title); free(s->f[i].author);
        }
        int n = 0;                              /* what is gone and was never read is forgotten */
        for (int i = 0; i < nbooks; i++) {
            if (books[i]->here || books[i]->read) books[n++] = books[i];
            else free_book(books[i]);
        }
        nbooks = n;
        library_sort();
        LOGI("read: found %d books in %d folders, in %d ms", s->n, s->folders, s->ms);
        free(s->f);
        free(s);
        if (on_change) on_change(app);
    }
    return 1;
}

void library_scan(capk_app *a, void (*changed)(capk_app *a))
{
    app = a;
    on_change = changed;
    if (scanning) return;
    if (scan_pipe[0] < 0) {
        if (pipe2(scan_pipe, O_CLOEXEC) < 0) return;
        fcntl(scan_pipe[0], F_SETFL, O_NONBLOCK);
        ALooper_addFd(ALooper_forThread(), scan_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_scan, NULL);
    }
    search *s = calloc(1, sizeof *s);
    pthread_t t;
    if (!s || pthread_create(&t, NULL, scan_work, s)) { free(s); return; }
    pthread_detach(t);
    scanning = 1;
}
int library_scanning(void) { return scanning; }
