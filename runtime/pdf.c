/* capk PDF: Android's PdfRenderer (by JNI, in jni.c) on a thread of its own, the only one to
 * touch it. The main thread sends it commands through a pipe, and it posts events back (capk_post):
 * pointers, whose memory goes with them. Closing the pipe ends the thread. */
#include "capk.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_WANT 16
#define MEASURE 32                      /* pages in one event, at most; fewer if a command waits */
#define MAX_PIXELS (64 << 20)
#define MAX_READ 32                     /* pages whose text was asked for */

struct capk_pdf {                       /* the main thread's */
    capk_app *app;
    capk_pdf_fn *fn;                    /* NULL once closed */
    void *user;
    int cmd;                            /* the pipe's end to write to */
    int pages, find;                    /* find: a number for each search, to know old results by */
    unsigned got;                       /* views that came back, drawn */
    float (*size)[2];
};

typedef struct {                        /* a command: what to draw, what to look for, or a page to read */
    int finding, reading, n, first, find;
    unsigned got;                       /* the main thread's, when it sent this */
    char *text;
    capk_pdf_view want[MAX_WANT];
} command;

typedef struct {
    capk_pdf *pdf;
    int what, page, n, find, ms;
    char error[120];
    float (*size)[2];                   /* SIZES: n of them from page on */
    capk_pdf_view view;
    capk_canvas img;
    capk_pdf_box *box;
    char *text;                         /* TEXT: what the lines are in */
    capk_pdf_line *line;
} event;

typedef struct {                        /* the thread's */
    capk_pdf *pdf;                      /* only to send back */
    capk__pdf *r;
    int fd, cmd, pages;
    int measured;                       /* pages so far */
    command now;                        /* what is left to draw */
    capk_pdf_view last[MAX_WANT];       /* the latest drawn, the n-th at n % MAX_WANT */
    unsigned drawn;                     /* how many */
    char *text;                         /* what to look for, or NULL */
    int find, first, searched;          /* from page first, searched pages so far */
    int read[MAX_READ], nread;          /* the pages to read */
} worker;

static void on_event(void *data);
static void post(event *e) { capk_post(on_event, e); }

static event *new_event(worker *w, int what)
{
    event *e = calloc(1, sizeof *e);
    if (!e) { LOGE("pdf: out of memory"); return NULL; }
    e->pdf = w->pdf;
    e->what = what;
    return e;
}

/* drawn already, on its way back when the command was sent */
static void leave_out(command *c, const capk_pdf_view *v)
{
    int n = 0;
    for (int i = 0; i < c->n; i++) if (memcmp(&c->want[i], v, sizeof *v)) c->want[n++] = c->want[i];
    c->n = n;
}

/* a command came, or the pipe was closed; with wait, once that is so */
static int commanded(const worker *w, int wait)
{
    struct pollfd p = { w->cmd, POLLIN, 0 };
    int k;
    while ((k = poll(&p, 1, wait ? -1 : 0)) < 0 && errno == EINTR) ;
    return k > 0;
}

/* the commands that came; with wait, wait for one. 0: closed */
static int commands(worker *w, int wait)
{
    for (;; wait = 0) {
        if (w->nread == MAX_READ || !commanded(w, wait)) return 1;
        command *c;
        if (read(w->cmd, &c, sizeof c) != (ssize_t)sizeof c) return 0;
        if (c->finding) {
            free(w->text);
            w->text = c->text;
            w->find = c->find;
            w->first = c->first;
            w->searched = 0;
        } else if (c->reading) {
            w->read[w->nread++] = c->first;
        } else {
            w->now = *c;
            for (unsigned k = c->got; k != w->drawn && w->drawn - k <= MAX_WANT; k++)
                leave_out(&w->now, &w->last[k % MAX_WANT]);
        }
        free(c);
    }
}

static void draw(worker *w)
{
    capk_pdf_view v = w->now.want[0];
    memmove(w->now.want, w->now.want + 1, (size_t)--w->now.n * sizeof v);
    event *e = new_event(w, CAPK_PDF_DRAWN);
    if (!e) return;
    int64_t t0 = capk_now_ns();
    e->view = v;
    e->img = (capk_canvas){ malloc((size_t)v.w * (size_t)v.h * 4), v.w, v.h, v.w };
    if (e->img.px && capk__pdf_draw(w->r, &v, e->img.px)) { free(e->img.px); e->img.px = NULL; }
    e->ms = (int)((capk_now_ns() - t0) / 1000000);
    w->last[w->drawn++ % MAX_WANT] = v;
    post(e);
}

static void measure(worker *w)
{
    int n = w->pages - w->measured < MEASURE ? w->pages - w->measured : MEASURE, done = n;
    event *e = new_event(w, CAPK_PDF_SIZES);
    if (e) e->size = calloc((size_t)n, sizeof *e->size);
    if (e && e->size) {
        for (done = 0; done < n && (!done || !commanded(w, 0)); done++)
            capk__pdf_size(w->r, w->measured + done, &e->size[done][0], &e->size[done][1]);
        e->page = w->measured;
        e->n = done;
        post(e);
    } else {
        free(e);
    }
    w->measured += done;
}

static void search(worker *w)
{
    if (w->searched < w->pages) {
        int page = (w->first + w->searched++) % w->pages;
        capk_pdf_box *box = NULL;
        int n = capk__pdf_find(w->r, page, w->text, &box);
        event *e = n > 0 ? new_event(w, CAPK_PDF_FOUND) : NULL;
        if (e) { e->page = page; e->n = n; e->box = box; e->find = w->find; post(e); }
        else free(box);
        return;
    }
    free(w->text);
    w->text = NULL;
    event *e = new_event(w, CAPK_PDF_SEARCHED);
    if (e) { e->find = w->find; post(e); }
}

/* the lines of text, which it cuts up, into line if that is not NULL; how many */
static int cut(char *text, capk_pdf_line *line)
{
    int n = 0;
    for (char *s = text; *(s += strspn(s, "\r\n")); n++) {
        size_t len = strcspn(s, "\r\n");
        int last = !s[len];
        if (line) { line[n].text = s; s[len] = 0; }
        s += len + (line && !last);
    }
    return n;
}

static void read_page(worker *w)
{
    event *e = new_event(w, CAPK_PDF_TEXT);
    int page = w->read[0], boxes = 0;
    memmove(w->read, w->read + 1, (size_t)--w->nread * sizeof *w->read);
    if (!e) return;
    int64_t t0 = capk_now_ns();
    e->page = page;
    e->text = capk__pdf_text(w->r, page, &e->box, &boxes);
    int n = e->text ? cut(e->text, NULL) : 0;
    if (n && boxes && (e->line = calloc((size_t)n, sizeof *e->line))) {
        capk_pdf_box all = e->box[0];
        for (int i = 1; i < boxes; i++) {
            const capk_pdf_box *b = &e->box[i];
            if (b->x0 < all.x0) all.x0 = b->x0;
            if (b->y0 < all.y0) all.y0 = b->y0;
            if (b->x1 > all.x1) all.x1 = b->x1;
            if (b->y1 > all.y1) all.y1 = b->y1;
        }
        e->n = cut(e->text, e->line);
        for (int i = 0; i < n; i++) e->line[i].box = boxes == n ? e->box[i] : all;
    }
    e->ms = (int)((capk_now_ns() - t0) / 1000000);
    post(e);
}

static void work(void *arg)
{
    worker *w = arg;
    event *e = new_event(w, CAPK_PDF_READY);
    char err[120] = "out of memory";
    if (e) w->r = capk__pdf_open(w->fd, &w->pages, err, sizeof err);
    else close(w->fd);
    if (e) {
        if (w->r && w->pages > 0) {
            float first[2] = { 0, 0 };
            capk__pdf_size(w->r, 0, &first[0], &first[1]);
            if ((e->size = malloc(sizeof *e->size))) memcpy(e->size, first, sizeof first);
            e->n = w->pages;
        } else {
            e->what = CAPK_PDF_FAILED;
            snprintf(e->error, sizeof e->error, "%s", w->r ? "it has no pages" : err);
        }
        post(e);
    }
    if (!w->r) w->pages = 0;
    while (commands(w, !w->now.n && w->measured == w->pages && !w->text && !w->nread)) {
        if (!w->r) { w->now.n = w->nread = 0; free(w->text); w->text = NULL; continue; }
        if (w->nread) read_page(w);                     /* takes milliseconds */
        else if (w->now.n) draw(w);
        else if (w->measured < w->pages) measure(w);
        else if (w->text) search(w);
    }
    if (w->r) capk__pdf_close(w->r);
    close(w->cmd);
    free(w->text);
}

static void gone(void *data)                            /* the thread is, and no event is on its way */
{
    worker *w = data;
    free(w->pdf->size);
    free(w->pdf);
    free(w);
}

static void on_event(void *data)
{
    event *e = data;
    capk_pdf *p = e->pdf;
    capk_pdf_event out = { e->what, e->error[0] ? e->error : NULL, e->view, &e->img, e->page, e->n, e->box, e->line };
    int tell = p->fn != NULL;
    if (e->what == CAPK_PDF_READY) {
        p->pages = 0;
        p->size = calloc((size_t)e->n, sizeof *p->size);
        float w = e->size && (*e->size)[0] > 0 ? (*e->size)[0] : 612, h = e->size && (*e->size)[1] > 0 ? (*e->size)[1] : 792;
        if (p->size) p->pages = e->n;
        for (int i = 0; i < p->pages; i++) { p->size[i][0] = w; p->size[i][1] = h; }
        if (!p->size) { out.what = CAPK_PDF_FAILED; out.error = "out of memory"; }
        LOGI("pdf: %d pages, the first %gx%g points", p->pages, (double)w, (double)h);
    } else if (e->what == CAPK_PDF_FAILED) {
        LOGE("pdf: does not open: %s", e->error);
    } else if (e->what == CAPK_PDF_SIZES) {
        for (int i = 0; i < e->n && e->page + i < p->pages; i++)
            if (e->size[i][0] > 0 && e->size[i][1] > 0) memcpy(p->size[e->page + i], e->size[i], sizeof *e->size);
        if (e->page + e->n >= p->pages) LOGI("pdf: all %d pages measured", p->pages);
    } else if (e->what == CAPK_PDF_DRAWN) {
        p->got++;
        LOGI("pdf: page %d drawn %dx%d of %dx%d in %d ms%s", e->view.page + 1, e->view.w, e->view.h, e->view.pw,
             e->view.ph, e->ms, e->img.px ? "" : ": failed");
    } else if (e->what == CAPK_PDF_TEXT) {
        LOGI("pdf: page %d has %d lines of text, read in %d ms", e->page + 1, e->n, e->ms);
    } else if (e->find != p->find) {
        tell = 0;                                   /* of an earlier search */
    }
    if (tell) p->fn(p->app, p->user, &out);
    free(e->img.px);
    free(e->size);
    free(e->box);
    free(e->text);
    free(e->line);
    free(e);
}

capk_pdf *capk_pdf_open(capk_app *a, int fd, capk_pdf_fn *fn, void *user)
{
    int cmd[2] = { -1, -1 };
    capk_pdf *p = calloc(1, sizeof *p);
    worker *w = calloc(1, sizeof *w);
    if (!p || !w || capk__java_ready(a) || pipe2(cmd, O_CLOEXEC)) goto bad;
    *p = (capk_pdf){ .app = a, .fn = fn, .user = user, .cmd = cmd[1] };
    w->pdf = p;
    w->fd = fd;
    w->cmd = cmd[0];
    if (capk_thread(work, gone, w)) goto bad;
    return p;
bad:
    LOGE("pdf: cannot start its thread");
    if (cmd[0] >= 0) { close(cmd[0]); close(cmd[1]); }
    close(fd);
    free(p);
    free(w);
    return NULL;
}

int capk_pdf_pages(const capk_pdf *p) { return p ? p->pages : 0; }

void capk_pdf_size(const capk_pdf *p, int page, float *w, float *h)
{
    int ok = p && page >= 0 && page < p->pages;
    *w = ok ? p->size[page][0] : 612;
    *h = ok ? p->size[page][1] : 792;
}

static void send(capk_pdf *p, command *c)
{
    if (write(p->cmd, &c, sizeof c) == (ssize_t)sizeof c) return;
    LOGE("pdf: cannot ask its thread: %s", strerror(errno));
    free(c->text);
    free(c);
}

void capk_pdf_want(capk_pdf *p, const capk_pdf_view *v, int n)
{
    command *c = p ? calloc(1, sizeof *c) : NULL;
    if (!c) return;
    c->got = p->got;
    for (int i = 0; i < n && c->n < MAX_WANT; i++)
        if (v[i].page >= 0 && v[i].page < p->pages && v[i].w > 0 && v[i].h > 0 && v[i].pw > 0 && v[i].ph > 0 &&
            (int64_t)v[i].w * v[i].h <= MAX_PIXELS) c->want[c->n++] = v[i];
    send(p, c);
}

int capk_pdf_finds(const capk_app *a) { return a->activity && a->activity->sdkVersion >= 35; }

int capk_pdf_find(capk_pdf *p, const char *text, int first)
{
    if (!p) return -1;
    p->find++;                                          /* results on their way are old now */
    if (text && !capk_pdf_finds(p->app)) return -1;
    command *c = calloc(1, sizeof *c);
    if (!c) return -1;
    c->finding = 1;
    c->find = p->find;
    c->first = p->pages && first >= 0 ? first % p->pages : 0;
    if (text && !(c->text = strdup(text))) { free(c); return -1; }
    send(p, c);
    return 0;
}

int capk_pdf_read(capk_pdf *p, int page)
{
    if (!p || page < 0 || page >= p->pages || !capk_pdf_finds(p->app)) return -1;
    command *c = calloc(1, sizeof *c);
    if (!c) return -1;
    c->reading = 1;
    c->first = page;
    send(p, c);
    return 0;
}

void capk_pdf_close(capk_pdf *p)
{
    if (!p) return;
    p->fn = NULL;
    close(p->cmd);
}
