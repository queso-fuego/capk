/* An EPUB on the screen. Chapters are laid out by threads, the one shown first and then its
 * neighbours, so that turning past the end of one does not wait; so are pictures decoded and
 * the book searched. Each job's result comes back through a pipe to the main thread, the only
 * one to change what is here. */
#include "views.h"
#include <android/looper.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define N_LAID 4                        /* chapters kept laid out */
#define N_PICS 12                       /* pictures kept decoded */
#define N_JOBS 2                        /* threads at once, beside a search */
#define MAX_HITS 500

typedef struct { epub *b; int refs; } shared;           /* the jobs read it too: the last one out closes it */

enum { LAY, PICTURE, FIND };
typedef struct {
    int what, gen;                      /* gen: of the look, the book or the search it is for */
    shared *b;
    int chapter;
    look l;                             /* LAY */
    laid *t;
    char *src;                          /* PICTURE */
    int w, h;
    capk_canvas img;
    char *text;                         /* FIND: one result for each chapter that has some, then done */
    hit *hits;
    int nhits, done;
} job;

typedef struct { int state, chapter; laid *t; unsigned used; } slot;    /* EMPTY, WAITING or READY (t NULL: unreadable) */
typedef struct { int state, chapter, w, h; char *src; capk_canvas img; unsigned used; } picture_slot;
enum { EMPTY, WAITING, READY };

static capk_app *app;
static void (*tell)(capk_app *a);
static shared *book_now;
static slot laids[N_LAID];
static picture_slot pics[N_PICS];
static unsigned clock_now;
static int jobs, done_pipe[2] = { -1, -1 };
static look now;
static int look_gen, book_gen;          /* old results are known by these */
static int find_gen;                    /* also read by the search's thread, to stop */

static place at;                        /* the first byte of the page shown */
static struct { int frac; char *id; } goal = { -1, NULL };     /* where in the chapter, once it is laid out */
static int mark_chapter, mark_from, mark_to;
static hit *hits;
static int nhits, searching;

/* ------------------------------------------------------------------ jobs */

static shared *hold(shared *b) { __atomic_add_fetch(&b->refs, 1, __ATOMIC_ACQ_REL); return b; }
static void let_go(shared *b)
{
    if (!b || __atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL)) return;
    epub_close(b->b);
    free(b);
}

static void free_job(job *j)
{
    laid_free(j->t);
    capk_image_free(&j->img);
    let_go(j->b);
    free(j->src);
    free(j->text);
    free(j->hits);
    free(j);
}

static void hand_back(job *j)
{
    if (write(done_pipe[1], &j, sizeof j) != (ssize_t)sizeof j) LOGE("read: cannot hand back a job");
}

/* the text around what was found, on one line */
static void around(const doc *d, int from, int len, hit *h)
{
    int a = from - 32 > 0 ? from - 32 : 0, k = 0;
    const char *s = d->text;
    while (a < from && ((unsigned char)s[a] & 0xc0) == 0x80) a++;
    if (a) { int b = a; while (b < from && s[b] != ' ' && s[b] != '\n') b++; if (b < from) a = b + 1; }
    h->from = from - a;
    h->to = from - a + len;
    for (int i = a; i < d->len && k < (int)sizeof h->text - 1; i++) h->text[k++] = s[i] == '\n' ? ' ' : s[i];
    while (k && k == (int)sizeof h->text - 1 && ((unsigned char)h->text[k - 1] & 0x80)) k--;    /* no part of a character */
    h->text[k] = 0;
    if (h->to > k) h->to = k;
    if (h->from > k) h->from = k;
}

static void find_all(job *j)            /* a job back for each chapter; j itself is the last */
{
    const epub *b = j->b->b;
    int first = j->chapter, total = 0;
    for (int i = 0; i < b->nch && total < MAX_HITS; i++) {
        if (__atomic_load_n(&find_gen, __ATOMIC_ACQUIRE) != j->gen) return;
        int c = (first + i) % b->nch, len;
        doc *d = epub_chapter(b, c);
        job *r = NULL;
        for (int p = d ? doc_find(d, j->text, 0, &len) : -1; p >= 0 && total < MAX_HITS; p = doc_find(d, j->text, p + len, &len)) {
            if (!r && !(r = calloc(1, sizeof *r))) break;
            hit *more = realloc(r->hits, (size_t)(r->nhits + 1) * sizeof *more);
            if (!more) break;
            r->hits = more;
            hit *h = &more[r->nhits++];
            h->at = (place){ c, p };
            h->len = len;
            around(d, p, len, h);
            total++;
        }
        doc_free(d);
        if (!r) continue;
        r->what = FIND;
        r->gen = j->gen;
        hand_back(r);
    }
}

static void *work(void *arg)
{
    job *j = arg;
    if (j->what == LAY) {
        j->t = lay_out(j->b->b, j->chapter, &j->l);
    } else if (j->what == PICTURE) {
        size_t n;
        char *d = epub_picture(j->b->b, j->chapter, j->src, 0, &n);
        if (d) capk_image_decode(d, n, j->w, j->h, &j->img);
        free(d);
    } else {
        find_all(j);
        j->done = 1;
    }
    hand_back(j);
    return NULL;
}

static int start(job *j)                /* takes j over: 1 if it runs */
{
    pthread_t t;
    if (done_pipe[1] < 0 || pthread_create(&t, NULL, work, j)) { free_job(j); return 0; }
    pthread_detach(t);
    return 1;
}

static void put_picture(job *j)
{
    for (int i = 0; i < N_PICS; i++) {
        picture_slot *p = &pics[i];
        if (p->state != WAITING || p->chapter != j->chapter || p->w != j->w || p->h != j->h || strcmp(p->src, j->src)) continue;
        p->state = READY;
        p->img = j->img;
        j->img.px = NULL;
        return;
    }
}

static void put_hits(job *j)
{
    hit *more = realloc(hits, (size_t)(nhits + j->nhits) * sizeof *more);
    if (!more) return;
    hits = more;
    int i = nhits;                      /* chapters come from the one shown on, and round again */
    while (i > 0 && place_before(j->hits[0].at, hits[i - 1].at)) i--;
    memmove(hits + i + j->nhits, hits + i, (size_t)(nhits - i) * sizeof *hits);
    memcpy(hits + i, j->hits, (size_t)j->nhits * sizeof *hits);
    nhits += j->nhits;
}

static int on_done(int fd, int events, void *data)
{
    (void)events; (void)data;
    job *j;
    while (read(fd, &j, sizeof j) == (ssize_t)sizeof j) {
        int fresh = 0;
        if (j->what == LAY) {
            jobs--;
            for (int i = 0; i < N_LAID && j->gen == look_gen; i++) {
                if (laids[i].state != WAITING || laids[i].chapter != j->chapter) continue;
                laids[i].state = READY;
                laids[i].t = j->t;
                fresh = 1;
                if (j->t) LOGI("read: chapter %d laid out, %d pages", j->chapter + 1, j->t->npg);
                else LOGE("read: chapter %d does not read", j->chapter + 1);
                j->t = NULL;
            }
        } else if (j->what == PICTURE) {
            jobs--;
            if (j->gen == book_gen) { put_picture(j); fresh = 1; }
        } else if (j->gen == find_gen) {
            if (j->nhits) put_hits(j);
            if (j->done) { searching = 0; LOGI("read: found %d", nhits); }
            fresh = 1;
        }
        free_job(j);
        if (fresh && book_now) tell(app);
    }
    return 1;
}

/* ------------------------------------------------------------------ chapters and pictures */

static const laid *laid_at(int chapter, int *state)
{
    for (int i = 0; i < N_LAID; i++)
        if (laids[i].state != EMPTY && laids[i].chapter == chapter) {
            laids[i].used = ++clock_now;
            if (state) *state = laids[i].state;
            return laids[i].t;
        }
    if (state) *state = EMPTY;
    return NULL;
}

static void forget_laid(void)
{
    look_gen++;
    for (int i = 0; i < N_LAID; i++) { laid_free(laids[i].t); laids[i] = (slot){ 0 }; }
}
static void forget_pictures(void)
{
    book_gen++;
    for (int i = 0; i < N_PICS; i++) { capk_image_free(&pics[i].img); free(pics[i].src); pics[i] = (picture_slot){ 0 }; }
}

/* lay out the chapter shown, then the next and the one before, as far as threads are free */
static void ask(void)
{
    static const int by[3] = { 0, 1, -1 };
    for (int k = 0; k < 3 && jobs < N_JOBS && now.w > 0; k++) {
        int c = at.a + by[k], state;
        if (c < 0 || c >= book_now->b->nch) continue;
        laid_at(c, &state);
        if (state != EMPTY) continue;
        slot *s = NULL;
        for (int i = 0; i < N_LAID; i++)        /* an empty one, or the one used longest ago */
            if (laids[i].state != WAITING && (!s || laids[i].used < s->used)) s = &laids[i];
        job *j = s ? calloc(1, sizeof *j) : NULL;
        if (!j) return;
        laid_free(s->t);
        *s = (slot){ WAITING, c, NULL, ++clock_now };
        *j = (job){ .what = LAY, .gen = look_gen, .b = hold(book_now), .chapter = c, .l = now };
        if (start(j)) jobs++;
        else s->state = EMPTY;
    }
}

/* for laid_draw; user is the chapter */
static const capk_canvas *get_picture(void *user, const char *src, int w, int h)
{
    int chapter = *(const int *)user;
    picture_slot *p = NULL;
    for (int i = 0; i < N_PICS; i++)
        if (pics[i].state != EMPTY && pics[i].chapter == chapter && pics[i].w == w && pics[i].h == h && !strcmp(pics[i].src, src)) {
            pics[i].used = ++clock_now;
            return pics[i].img.px ? &pics[i].img : NULL;
        }
    if (jobs >= N_JOBS) return NULL;            /* asked again when one is done */
    for (int i = 0; i < N_PICS; i++)
        if (pics[i].state != WAITING && (!p || pics[i].used < p->used)) p = &pics[i];
    char *name = p ? strdup(src) : NULL, *same = p ? strdup(src) : NULL;
    job *j = name && same ? calloc(1, sizeof *j) : NULL;
    if (!j) { free(name); free(same); return NULL; }
    capk_image_free(&p->img);
    free(p->src);
    *p = (picture_slot){ WAITING, chapter, w, h, name, { NULL, 0, 0, 0 }, ++clock_now };
    *j = (job){ .what = PICTURE, .gen = book_gen, .b = hold(book_now), .chapter = chapter, .src = same, .w = w, .h = h };
    if (start(j)) jobs++;
    else p->state = READY;                      /* as one that does not decode */
    return NULL;
}

/* ------------------------------------------------------------------ the place */

static void set_goal(int frac, const char *id)
{
    free(goal.id);
    goal.id = id ? strdup(id) : NULL;
    goal.frac = frac;
}

/* the chapter shown, if it is laid out, with the place worked out: at is in it then */
static const laid *settle(void)
{
    const laid *t = book_now ? laid_at(at.a, NULL) : NULL;
    if (!t) return NULL;
    if (goal.id) at.b = doc_anchor(t->d, goal.id);
    else if (goal.frac >= 0) at.b = (int)((int64_t)t->d->len * goal.frac / 10000);
    if (goal.id || goal.frac >= 0) set_goal(-1, NULL);
    if (at.b == INT_MAX) at.b = t->pg[t->npg - 1].from;         /* turned back to: the last page */
    if (at.b < 0) at.b = 0;
    if (at.b >= t->d->len) at.b = t->d->len ? t->d->len - 1 : 0;
    return t;
}

int epubview_can_turn(int by)
{
    const laid *t = settle();
    int i = t ? laid_page(t, at.b) + by : -1, chapter = at.a + by;
    return book_now && ((t && i >= 0 && i < t->npg) || (chapter >= 0 && chapter < book_now->b->nch));
}

int epubview_turn(int by)
{
    if (!book_now) return 0;
    const laid *t = settle();
    int i = t ? laid_page(t, at.b) + by : -1;
    if (t && i >= 0 && i < t->npg) { at.b = t->pg[i].from; return 1; }
    if (!t && (goal.id || goal.frac >= 0)) return 0;            /* still on its way there */
    if (at.a + by < 0 || at.a + by >= book_now->b->nch) return 0;
    at.a += by;
    at.b = by > 0 ? 0 : INT_MAX;                                /* settle makes that the last page */
    return 1;
}

place epubview_place(void)
{
    const laid *t = settle();
    place p = at;
    if (!t && p.b == INT_MAX) p.b = 0;
    return p;
}

int epubview_page(int *pages)
{
    const laid *t = settle();
    *pages = t ? t->npg : 0;
    return t ? laid_page(t, at.b) : -1;
}

int epubview_permille(void)
{
    const laid *t = settle();
    const epub *b = book_now ? book_now->b : NULL;
    if (!b || b->bytes <= 0) return 0;
    if (t && at.a == b->nch - 1 && laid_page(t, at.b) == t->npg - 1) return 1000;       /* read to the end */
    int64_t before = b->ch[at.a].before, size = (at.a + 1 < b->nch ? b->ch[at.a + 1].before : b->bytes) - before;
    double in = t && t->d->len ? (double)at.b / t->d->len : 0;
    return (int)(((double)before + (double)size * in) * 1000 / (double)b->bytes);
}

void epubview_go(place to, int marked)
{
    if (!book_now) return;
    set_goal(-1, NULL);
    at = to;
    if (at.a < 0 || at.a >= book_now->b->nch) at = (place){ 0, 0 };
    mark_chapter = at.a;
    mark_from = at.b;
    mark_to = marked ? at.b + marked : 0;
}

void epubview_go_contents(int i)
{
    if (!book_now || i < 0 || i >= book_now->b->ntoc) return;
    const contents *c = &book_now->b->toc[i];
    epubview_go((place){ c->chapter, 0 }, 0);
    set_goal(-1, c->id);
}

void epubview_go_permille(int permille)
{
    if (!book_now) return;
    const epub *b = book_now->b;
    int64_t to = b->bytes * permille / 1000;
    int c = 0;
    while (c + 1 < b->nch && b->ch[c + 1].before <= to) c++;
    int64_t size = (c + 1 < b->nch ? b->ch[c + 1].before : b->bytes) - b->ch[c].before;
    epubview_go((place){ c, 0 }, 0);
    set_goal(size > 0 ? (int)((to - b->ch[c].before) * 10000 / size) : 0, NULL);
}

int epubview_contents(void)
{
    const laid *t = settle();
    int best = -1, pg = t ? laid_page(t, at.b) : 0, end = t && pg + 1 < t->npg ? t->pg[pg + 1].from : INT_MAX;
    for (int i = 0; book_now && i < book_now->b->ntoc; i++) {
        const contents *c = &book_now->b->toc[i];
        int b = c->id && t && c->chapter == at.a ? doc_anchor(t->d, c->id) : 0;
        if (c->chapter < at.a || (c->chapter == at.a && b < end)) best = i;     /* one that starts on the page counts */
    }
    return best;
}

int epubview_shows(place p)
{
    const laid *t = settle();
    return t && p.a == at.a && laid_page(t, p.b) == laid_page(t, at.b);
}

void epubview_text(char *s, size_t n)
{
    const laid *t = settle();
    size_t k = 0;
    for (int i = t ? t->pg[laid_page(t, at.b)].from : 0; t && i < t->d->len && k + 1 < n; i++) {
        const char *d = t->d->text + i;
        if (!strncmp(d, OBJECT, 3)) { i += 2; continue; }
        char c = *d == '\n' ? ' ' : *d;
        if (c != ' ' || (k && s[k - 1] != ' ')) s[k++] = c;
    }
    while (k && k + 1 == n && ((unsigned char)s[k - 1] & 0x80)) k--;
    s[k] = 0;
}

int epubview_tap(int x, int y, int slop, char *url, size_t n)
{
    const laid *t = settle();
    int i = t ? laid_link(t, laid_page(t, at.b), x, y, slop) : -1;
    if (i < 0) return 0;
    const char *href = t->d->link[i];
    if (!strncasecmp(href, "http://", 7) || !strncasecmp(href, "https://", 8) || !strncasecmp(href, "mailto:", 7)) {
        snprintf(url, n, "%s", href);
        return 2;
    }
    char *id = NULL;
    int c = epub_link(book_now->b, at.a, href, &id);
    if (c < 0) return 0;
    epubview_go((place){ c, 0 }, 0);
    set_goal(-1, id);
    free(id);
    return 1;
}

/* ------------------------------------------------------------------ drawing */

void epubview_look(const fonts *f, int px, int dpi, int w, int h)
{
    look l = { f, w, h, px, dpi };
    if (!memcmp(&l, &now, sizeof l)) return;
    if (now.w) settle();                        /* the place as a byte, before the pages change */
    now = l;
    forget_laid();
}

static void draw_page(capk_app *a, capk_canvas *c, int chapter, int i, int x, int y, const inks *k)
{
    int state, marked = mark_to && chapter == mark_chapter;
    const laid *t = laid_at(chapter, &state);
    if (t) {
        laid_draw(c, t, i < 0 ? t->npg - 1 : i, x, y, k, marked ? mark_from : 0, marked ? mark_to : 0, get_picture, &chapter);
        return;
    }
    capk_box b = { x, y, now.w, now.h };
    if (state == READY) capk_text_center(c, b, capk_dp(a, 2), k->dim, "THIS PART DOES NOT READ");
}

void epubview_draw(capk_app *a, capk_canvas *c, int x, int y, const inks *k, float dx)
{
    if (!book_now) return;
    const laid *t = settle();
    int i = t ? laid_page(t, at.b) : 0, by = dx < 0 ? 1 : -1, d = (int)dx;
    draw_page(a, c, at.a, i, x + d, y, k);
    if (d) {                                    /* the page coming in from the side */
        int chapter = at.a, next = i + by;
        if (!t || next < 0 || next >= t->npg) { chapter += by; next = by > 0 ? 0 : -1; }
        if (chapter >= 0 && chapter < book_now->b->nch) draw_page(a, c, chapter, next, x + d + by * a->width, y, k);
    }
    ask();
}

/* ------------------------------------------------------------------ the book */

int epubview_open(capk_app *a, const char *path, place to, char *err, size_t n, void (*changed)(capk_app *a))
{
    epubview_close();
    app = a;
    tell = changed;
    if (done_pipe[0] < 0 && pipe2(done_pipe, O_CLOEXEC) == 0) {
        fcntl(done_pipe[0], F_SETFL, O_NONBLOCK);
        ALooper_addFd(ALooper_forThread(), done_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_done, NULL);
    }
    epub *b = epub_open(path, err, n);
    shared *s = b ? calloc(1, sizeof *s) : NULL;
    if (!s) { epub_close(b); return -1; }
    s->b = b;
    s->refs = 1;
    book_now = s;
    epubview_go(to, 0);
    LOGI("read: \"%s\" has %d chapters, %d contents", b->title, b->nch, b->ntoc);
    return 0;
}

void epubview_close(void)
{
    epubview_find(NULL);
    forget_laid();
    forget_pictures();
    set_goal(-1, NULL);
    mark_to = 0;
    let_go(book_now);
    book_now = NULL;
}

const epub *epubview_book(void) { return book_now ? book_now->b : NULL; }

void epubview_find(const char *text)
{
    int gen = __atomic_add_fetch(&find_gen, 1, __ATOMIC_ACQ_REL);       /* a search under way stops */
    free(hits);
    hits = NULL;
    nhits = searching = 0;
    if (!text || !book_now) return;
    job *j = calloc(1, sizeof *j);
    if (!j) return;
    *j = (job){ .what = FIND, .gen = gen, .b = hold(book_now), .chapter = at.a, .text = strdup(text) };
    if (!j->text) free_job(j);
    else searching = start(j);
}

int epubview_hits(const hit **h)
{
    *h = hits;
    return nhits;
}
int epubview_searching(void) { return searching; }
