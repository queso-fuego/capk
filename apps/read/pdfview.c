#include "views.h"
#include "paragraphs.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ZOOM 8.0f
#define N_PAGES 7                       /* whole pages kept drawn */
#define N_SEEN 8                        /* on the screen at once */
#define MAX_ASK (2 * N_SEEN + 3)        /* those whole and sharp, and the ones beside them */
#define MAX_BASE (6 << 20)              /* pixels of a whole page; a longer one is drawn smaller */

typedef struct {                        /* a view that was drawn; img.px NULL: it failed */
    capk_pdf_view v;
    capk_canvas img;
    int used;
} drawn;

static capk_pdf *pdf;
static void (*tell)(capk_app *a);
static char error[120];                 /* why it does not open; empty if it does */
static int single, invert;
static int page;                        /* the one at the top of the view, or the one shown */
static float top;                       /* the view's top, in this page's heights; below 0 if a single page is
                                           shorter than the view and in its middle */
static float cx, zoom;                  /* the middle of the view across the page, 0..1 */
static float column;                    /* single: cx as the finger came down, for the next page */
static capk_box view;                   /* as last drawn in */
static drawn whole[N_PAGES], sharp[N_SEEN];
static capk_pdf_view asked[MAX_ASK];
static int nasked;
static capk_pdf_box *found;             /* what a search found: boxes, and the pages they are on */
static int *found_page, nfound;
static hit *hits;
static int nhits, searching;
/* what is written on the pages around here, while a screen reader is on */
static struct { int page, used, known, n; paragraph *p; } written[N_SEEN + 2];
enum { N_WRITTEN = sizeof written / sizeof *written };

/* ------------------------------------------------------------------ where the pages are */

static int gap(void) { return view.w / 60 + 1; }

/* page i's size on the screen */
static void size_at(int i, float z, float *w, float *h)
{
    float pw, ph;
    capk_pdf_size(pdf, i, &pw, &ph);
    float s = view.w / pw;
    if (single && view.h / ph < s) s = view.h / ph;
    *w = pw * s * z;
    *h = ph * s * z;
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

/* the middle of the view along a page of which it shows 2 * half, kept from going past its ends */
static float inside(float c, float half)
{
    return half >= 0.5f ? 0.5f : c < half ? half : c > 1 - half ? 1 - half : c;
}

static void clamp(void)
{
    int n = pdfview_pages();
    if (!n || view.w <= 0 || view.h <= 0) return;
    if (page < 0) { page = 0; top = 0; }
    if (page >= n) { page = n - 1; top = 0; }
    zoom = zoom < 1 ? 1 : zoom > MAX_ZOOM ? MAX_ZOOM : zoom;
    float w, h;
    size_at(page, zoom, &w, &h);
    float half = view.w / (2 * w);                      /* of the view, in the page's width */
    cx = inside(cx, half);
    if (single) {
        half = view.h / (2 * h);
        top = inside(top + half, half) - half;
        return;
    }
    float y = top * h;                                  /* the view's top, from this page's */
    while (y >= h + gap() && page + 1 < n) { y -= h + gap(); size_at(++page, zoom, &w, &h); }
    while (y < 0 && page > 0) { size_at(--page, zoom, &w, &h); y += h + gap(); }
    if (y < 0) y = 0;
    float below = h - y;                                /* the last page ends at the view's bottom */
    for (int i = page + 1; i < n && below < view.h; i++) {
        float w1, h1;
        size_at(i, zoom, &w1, &h1);
        below += gap() + h1;
    }
    for (y -= below < view.h ? view.h - below : 0; y < 0 && page > 0; ) {
        size_at(--page, zoom, &w, &h);
        y += h + gap();
    }
    top = (y < 0 ? 0 : y) / h;
}

/* Single: where a page comes in, turned to by 1 or -1: at its top, or its bottom going back, and
   as far across as the last one was. One read to its right edge has the next start at the left. */
static void arrive(int i, int by, float *x, float *t)
{
    float w, h, half;
    size_at(page, zoom, &w, &h);
    half = view.w / (2 * w);
    *x = column;
    if (half < 0.5f && by > 0 && column > 1 - half - 0.01f) *x = 0;
    if (half < 0.5f && by < 0 && column < half + 0.01f) *x = 1;
    size_at(i, zoom, &w, &h);
    *x = inside(*x, view.w / (2 * w));
    half = view.h / (2 * h);
    *t = inside(by > 0 ? 0 : 1, half) - half;
}

/* the pages on the screen and their boxes */
static int pages_seen(float dx, int *which, capk_box *b)
{
    int n = 0, count = pdfview_pages();
    float w, h;
    if (single) {
        int side = dx < 0 ? 1 : dx > 0 ? -1 : 0;
        for (int k = 0; k < 2; k++) {
            int i = page + k * side;
            if ((k && !side) || i < 0 || i >= count) continue;
            float at = cx, t = top;
            if (k) arrive(i, side, &at, &t);
            size_at(i, zoom, &w, &h);
            float x = view.x + view.w / 2.0f - at * w + dx + (float)(k * side) * (view.w + gap());
            which[n] = i;
            b[n++] = (capk_box){ (int)lroundf(x), (int)lroundf(view.y - t * h), (int)lroundf(w), (int)lroundf(h) };
        }
        return n;
    }
    size_at(page, zoom, &w, &h);
    float y = view.y - top * h;
    for (int i = page; i < count && y < view.y + view.h && n < N_SEEN; i++) {
        size_at(i, zoom, &w, &h);
        which[n] = i;
        b[n++] = (capk_box){ (int)lroundf(view.x + view.w / 2.0f - cx * w), (int)lroundf(y), (int)lroundf(w),
                             (int)lroundf(h) };
        y += h + gap();
    }
    return n;
}

/* ------------------------------------------------------------------ what was drawn */

static void drop(drawn *d)
{
    capk_image_free(&d->img);
    memset(d, 0, sizeof *d);
}
static void drop_all(void)
{
    for (int i = 0; i < N_PAGES; i++) drop(&whole[i]);
    for (int i = 0; i < N_SEEN; i++) drop(&sharp[i]);
    nasked = 0;
}

static int same(const capk_pdf_view *a, const capk_pdf_view *b) { return !memcmp(a, b, sizeof *a); }

/* page i, whole, as it fits the view */
static capk_pdf_view whole_view(int i)
{
    float w, h;
    size_at(i, 1, &w, &h);
    float s = w * h > MAX_BASE ? sqrtf(MAX_BASE / (w * h)) : 1;
    int pw = (int)lroundf(w * s), ph = (int)lroundf(h * s);
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    return (capk_pdf_view){ i, pw, ph, 0, 0, pw, ph };
}

static drawn *find_drawn(drawn *d, int n, const capk_pdf_view *v)
{
    for (int i = 0; i < n; i++) if (d[i].used && same(&d[i].v, v)) return &d[i];
    return NULL;
}

/* v is of page i as big as in b, and has all of the box on (both are on the screen) */
static int covers(const capk_pdf_view *v, int i, capk_box b, capk_box on)
{
    int x = on.x - b.x, y = on.y - b.y;
    return v->page == i && v->pw == b.w && v->ph == b.h && v->x <= x && v->y <= y && v->x + v->w >= x + on.w &&
           v->y + v->h >= y + on.h;
}

static void invert_image(capk_canvas *img)
{
    for (size_t i = 0, n = (size_t)img->stride * (size_t)img->h; img->px && i < n; i++) img->px[i] ^= 0xffffff;
}

static void keep_drawn(const capk_pdf_event *e)
{
    const capk_pdf_view *v = &e->view;
    int is_whole = v->w == v->pw && v->h == v->ph && !v->x && !v->y;
    drawn *d = is_whole ? whole : sharp, *to = NULL;
    int n = is_whole ? N_PAGES : N_SEEN;
    for (int i = 0; i < n && !to; i++) if (d[i].used && d[i].v.page == v->page) to = &d[i];    /* its old one */
    for (int i = 0; i < n && !to; i++) if (!d[i].used) to = &d[i];
    if (!to) to = d;                                                    /* else the farthest from here */
    for (int i = 0; i < n && to->used && to->v.page != v->page; i++)
        if (abs(d[i].v.page - page) > abs(to->v.page - page)) to = &d[i];
    drop(to);
    to->v = *v;
    to->img = *e->img;
    to->used = 1;
    e->img->px = NULL;                                  /* ours now */
    if (invert) invert_image(&to->img);
}

static void on_pdf(capk_app *a, void *user, const capk_pdf_event *e)
{
    (void)user;
    if (e->what == CAPK_PDF_FAILED) {
        snprintf(error, sizeof error, "%s", e->error);
    } else if (e->what == CAPK_PDF_DRAWN) {
        keep_drawn(e);
    } else if (e->what == CAPK_PDF_FOUND) {
        capk_pdf_box *b = realloc(found, (size_t)(nfound + e->n) * sizeof *b);
        if (b) found = b;
        int *pg = realloc(found_page, (size_t)(nfound + e->n) * sizeof *pg);
        if (pg) found_page = pg;
        hit *h = realloc(hits, (size_t)(nhits + 1) * sizeof *h);
        if (h) hits = h;
        if (!b || !pg || !h) return;
        for (int i = 0; i < e->n; i++) { found[nfound] = e->box[i]; found_page[nfound++] = e->page; }
        float w, ph;
        capk_pdf_size(pdf, e->page, &w, &ph);
        float y = e->box[0].y0 / ph - 0.15f;            /* shown with what is just above it */
        int i = nhits++;                                /* in the book's order */
        for (; i > 0 && hits[i - 1].at.a > e->page; i--) hits[i] = hits[i - 1];
        hits[i] = (hit){ { e->page, y > 0 ? (int)(y * 10000) : 0 }, .n = e->n };
        snprintf(hits[i].text, sizeof hits[i].text, "Page %d", e->page + 1);
    } else if (e->what == CAPK_PDF_TEXT) {
        for (int i = 0; i < N_WRITTEN; i++)
            if (written[i].used && !written[i].known && written[i].page == e->page) {
                written[i].n = paragraphs(e->line, e->n, &written[i].p);
                written[i].known = 1;
            }
    } else if (e->what == CAPK_PDF_SEARCHED) {
        searching = 0;
    }
    tell(a);
}

/* ------------------------------------------------------------------ drawing */

/* the paper of what was found turns the mark's color, its letters stay: as a felt pen would */
static void tint(capk_canvas *c, capk_box b, uint32_t color)
{
    capk_box all = { 0, 0, c->w, c->h };
    b = capk_cross(b, all);
    for (int y = b.y; y < b.y + b.h; y++) {
        uint32_t *px = c->px + (size_t)y * (size_t)c->stride + b.x;
        for (int x = 0; x < b.w; x++) {
            uint32_t out = 0xff000000u;
            for (int s = 0; s < 24; s += 8) {
                uint32_t v = px[x] >> s & 255, k = color >> s & 255;
                out |= (invert ? 255 - (255 - v) * (255 - k / 2) / 255 : v * k / 255) << s;
            }
            px[x] = out;
        }
    }
}

/* page i in b, of which only what is in the box in shows */
static void draw_page(capk_app *a, capk_canvas *c, const palette *p, int i, capk_box b, capk_box in)
{
    capk_box on = capk_cross(b, in);
    if (!on.w || !on.h) return;
    capk_pdf_view v = whole_view(i);
    drawn *d = find_drawn(whole, N_PAGES, &v);
    /* the canvas stands for that box, so that a page does not draw over the bars' place */
    capk_canvas part = { c->px + (size_t)in.y * (size_t)c->stride + in.x, in.w, in.h, c->stride };
    int covered = 0;                                    /* by a part drawn at this zoom */
    for (int k = 0; k < N_SEEN; k++) covered |= sharp[k].used && sharp[k].img.px && covers(&sharp[k].v, i, b, on);
    if (!covered && d && d->img.px) {
        capk_image_draw(&part, &d->img, b.x - in.x, b.y - in.y, b.w, b.h);
    } else if (!covered) {
        char s[48];
        capk_rect(c, on.x, on.y, on.w, on.h, invert ? RGB(0, 0, 0) : RGB(255, 255, 255));
        snprintf(s, sizeof s, d ? "PAGE %d DOES NOT DRAW" : "PAGE %d", i + 1);
        if (on.h > capk_dp(a, 40)) capk_text_center(c, on, capk_dp(a, 2), p->dim, s);
    }
    for (int k = 0; k < N_SEEN; k++) {                  /* over it, what was drawn at this zoom */
        const capk_pdf_view *w = &sharp[k].v;
        if (sharp[k].used && sharp[k].img.px && w->page == i && w->pw == b.w && w->ph == b.h)
            capk_image_draw(&part, &sharp[k].img, b.x + w->x - in.x, b.y + w->y - in.y, w->w, w->h);
    }
    float pw, ph;
    capk_pdf_size(pdf, i, &pw, &ph);
    for (int k = 0; k < nfound; k++) {
        if (found_page[k] != i) continue;
        const capk_pdf_box *f = &found[k];
        float sx = b.w / pw, sy = b.h / ph;
        capk_box m = { b.x + (int)(f->x0 * sx), b.y + (int)(f->y0 * sy), (int)((f->x1 - f->x0) * sx) + 1,
                       (int)((f->y1 - f->y0) * sy) + 1 };
        tint(c, capk_cross(m, on), p->mark);
    }
}

/* The part of page i, in b, to draw as sharp as it is zoomed: what shows, and some around it, so that
   a drag does not need another at once. One asked for before that still does is kept to. */
static capk_pdf_view sharp_view(int i, capk_box b, capk_box on)
{
    for (int k = 0; k < nasked; k++) if (covers(&asked[k], i, b, on)) return asked[k];
    capk_box more = capk_cross(b, capk_inset(on, -view.w / 8));
    return (capk_pdf_view){ i, b.w, b.h, more.x - b.x, more.y - b.y, more.w, more.h };
}

/* what is missing, the most important first: the pages seen, their sharp parts, the ones beside;
   moving: no sharp parts, as they would come too late */
static void ask(const int *which, const capk_box *b, int n, int moving)
{
    capk_pdf_view want[MAX_ASK], v;
    int k = 0;
    for (int i = 0; i < n; i++) {
        v = whole_view(which[i]);
        if (!find_drawn(whole, N_PAGES, &v)) want[k++] = v;
    }
    for (int i = 0; i < n && !moving; i++) {
        capk_box on = capk_cross(b[i], view);
        int have = 0;
        v = whole_view(which[i]);
        if (!on.w || !on.h || (v.pw >= b[i].w && v.ph >= b[i].h)) continue;
        for (int j = 0; j < N_SEEN; j++) have |= sharp[j].used && covers(&sharp[j].v, which[i], b[i], on);
        if (!have) want[k++] = sharp_view(which[i], b[i], on);
    }
    for (int i = 1; i <= 2; i++) {
        int next = which[n - 1] + i, before = which[0] - i;
        if (next < pdfview_pages() && (v = whole_view(next), !find_drawn(whole, N_PAGES, &v))) want[k++] = v;
        if (before >= 0 && i == 1 && (v = whole_view(before), !find_drawn(whole, N_PAGES, &v))) want[k++] = v;
    }
    if (k == nasked && !memcmp(want, asked, (size_t)k * sizeof *want)) return;
    memcpy(asked, want, (size_t)k * sizeof *want);
    nasked = k;
    capk_pdf_want(pdf, want, k);
}

/* the sharp parts of pages that are gone, or were zoomed otherwise: each takes as much as a screen */
static void drop_stale(const int *which, const capk_box *b, int n)
{
    for (int k = 0; k < N_SEEN; k++) {
        int keep = 0;
        for (int i = 0; i < n; i++)
            keep |= sharp[k].v.page == which[i] && sharp[k].v.pw == b[i].w && sharp[k].v.ph == b[i].h;
        if (sharp[k].used && !keep) drop(&sharp[k]);
    }
}

void pdfview_draw(capk_app *a, capk_canvas *c, capk_box v, const palette *p, float dx, int moving)
{
    int which[N_SEEN];
    capk_box b[N_SEEN], all = { 0, 0, c->w, c->h };
    view = capk_cross(v, all);
    if (!pdfview_pages() || !view.w || !view.h) return;
    clamp();
    int n = pages_seen(dx, which, b);
    if (!moving) drop_stale(which, b, n);
    for (int i = 0; i < n; i++) {
        capk_box in = view;                             /* a page sliding in or out has a screen of its own */
        if (single) in.x += (int)lroundf(dx) + (which[i] - page) * (view.w + gap());
        draw_page(a, c, p, which[i], b[i], capk_cross(in, view));
    }
    if (n) ask(which, b, n, moving);
}

/* ------------------------------------------------------------------ for a screen reader */

static void forget_words(int i)
{
    free(written[i].p);
    memset(&written[i], 0, sizeof written[i]);
}

/* the place of page i's words, which are asked for if need be; -1: they cannot be */
static int words_of(int i)
{
    int to = 0;
    for (int k = 0; k < N_WRITTEN; k++) if (written[k].used && written[k].page == i) return k;
    for (int k = 0; k < N_WRITTEN; k++) {           /* a free one, or the farthest from here */
        if (!written[k].used) { to = k; break; }
        if (abs(written[k].page - page) > abs(written[to].page - page)) to = k;
    }
    if (capk_pdf_read(pdf, i)) return -1;
    forget_words(to);
    written[to].page = i;
    written[to].used = 1;
    return to;
}

int pdfview_words(void)
{
    int k = pdfview_pages() ? words_of(page) : -1;
    return k < 0 || !written[k].known ? -1 : written[k].n > 0;
}

/* what scrolls: at is in thousandths of a page, but for the end */
void pdfview_access_list(capk_canvas *c)
{
    int which[N_SEEN];
    capk_box b[N_SEEN];
    if (single || !pdfview_pages() || !view.w || !view.h) return;
    int n = pages_seen(0, which, b);
    capk_box last = b[n - 1];
    int end = which[n - 1] == pdfview_pages() - 1 && last.y + last.h <= view.y + view.h + 1;
    float at = ((float)page + top) * 1000;
    capk_access_list(c, view, at, end ? at : (float)pdfview_pages() * 1000);
}

void pdfview_access(capk_canvas *c)
{
    int which[N_SEEN];
    capk_box b[N_SEEN];
    if (!pdfview_pages() || !view.w || !view.h) return;
    int n = pages_seen(0, which, b);
    for (int i = 0; i < n; i++) {
        float w, h;
        int k = words_of(which[i]);
        capk_pdf_size(pdf, which[i], &w, &h);
        float sx = (float)b[i].w / w, sy = (float)b[i].h / h;
        for (int j = 0; k >= 0 && j < written[k].n; j++) {
            const paragraph *p = &written[k].p[j];
            int x = b[i].x + (int)(p->box.x0 * sx), y = b[i].y + (int)(p->box.y0 * sy);
            capk_box in = capk_cross((capk_box){ x, y, (int)((p->box.x1 - p->box.x0) * sx) + 1, (int)((p->box.y1 - p->box.y0) * sy) + 1 }, view);
            if (!in.w || !in.h) continue;
            capk_access(c, in, CAPK_TEXT, p->text);
            capk_access_is(CAPK_AFTER, NULL);
        }
    }
    if (single && pdfview_can_turn(1)) words_of(page + 1);      /* it is there when that page is */
}

/* ------------------------------------------------------------------ the book */

int pdfview_open(capk_app *a, int fd, place at, int one, int inv, void (*changed)(capk_app *a))
{
    pdfview_close();
    tell = changed;
    single = one;
    invert = inv;
    zoom = 1;
    cx = column = 0.5f;
    pdfview_go(at);
    pdf = capk_pdf_open(a, fd, on_pdf, NULL);
    return pdf ? 0 : -1;
}

void pdfview_close(void)
{
    pdfview_find(NULL);
    capk_pdf_close(pdf);
    pdf = NULL;
    *error = 0;
    drop_all();
    for (int i = 0; i < N_WRITTEN; i++) forget_words(i);
}

const char *pdfview_error(void) { return *error ? error : NULL; }
int pdfview_pages(void) { return capk_pdf_pages(pdf); }
float pdfview_zoomed(void) { return zoom; }

void pdfview_mode(int one, int inv)
{
    if (one != single) {
        single = one;
        zoom = 1;
        cx = 0.5f;
        top = 0;
        for (int i = 0; i < N_SEEN; i++) drop(&sharp[i]);
    }
    if (inv != invert) {
        invert = inv;
        for (int i = 0; i < N_PAGES; i++) invert_image(&whole[i].img);
        for (int i = 0; i < N_SEEN; i++) invert_image(&sharp[i].img);
    }
}

int pdfview_can_turn(int by) { return page + by >= 0 && page + by < pdfview_pages(); }

int pdfview_turn(int by)
{
    if (!pdfview_can_turn(by)) return 0;
    top = 0;
    if (single && view.w > 0) arrive(page + by, by, &cx, &top);
    page += by;
    column = cx;
    clamp();
    return 1;
}

void pdfview_grab(void) { column = cx; }

past pdfview_scroll(float dx, float dy)
{
    float w, h;
    if (!pdfview_pages() || view.w <= 0) return (past){ 0, 0 };
    size_at(page, zoom, &w, &h);
    float x = cx -= dx / w, y = top -= dy / h;
    clamp();
    return (past){ (cx - x) * w, single ? (top - y) * h : 0 };
}

void pdfview_set_zoom(int percent, int across)
{
    zoom = percent > 100 ? (float)percent / 100 : 1;
    cx = column = (float)across / 1000;
    clamp();
}
int pdfview_across(void) { return (int)lroundf(cx * 1000); }

void pdfview_zoom(float by, float x, float y)
{
    float w, h, w1, h1;
    if (!pdfview_pages() || view.w <= 0) return;
    float z = zoom * by;
    z = z < 1 ? 1 : z > MAX_ZOOM ? MAX_ZOOM : z;
    /* the page's point under x, y stays there; y may be on a later page than the first */
    size_at(page, zoom, &w, &h);
    float ix = cx + (x - view.x - view.w / 2.0f) / w;
    float down = top * h + y - view.y;
    while (!single && down > h + gap() && page + 1 < pdfview_pages()) {
        down -= h + gap();
        size_at(++page, zoom, &w, &h);
    }
    size_at(page, z, &w1, &h1);
    top = down / h - (y - view.y) / h1;
    cx = ix - (x - view.x - view.w / 2.0f) / w1;
    zoom = z;
    clamp();
}

place pdfview_place(void)
{
    return (place){ page, top > 0 ? (int)(top * 10000 + 0.5f) : 0 };
}
int pdfview_permille(void)
{
    int n = pdfview_pages();
    return n > 1 ? page * 1000 / (n - 1) : 1000;
}
int pdfview_shows(place at) { return at.a == page; }

void pdfview_go(place at)
{
    page = at.a;
    top = (float)at.b / 10000;
    clamp();
}

int pdfview_find(const char *text)
{
    free(found); free(found_page); free(hits);
    found = NULL;
    found_page = NULL;
    hits = NULL;
    nfound = nhits = 0;
    searching = 0;
    if (!pdf) return -1;
    int r = capk_pdf_find(pdf, text, page);
    searching = text && r == 0;
    return r;
}

int pdfview_hits(const hit **h)
{
    *h = hits;
    return nhits;
}
int pdfview_searching(void) { return searching; }
