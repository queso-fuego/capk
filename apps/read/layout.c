#include "layout.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    laid *t;
    const epub *b;
    const para *p;
    int (*pics)[2];                     /* each picture's size on the page */
    int r;                              /* the run last looked at */
    int failed;
} layout;

static const capk_font *font_of(const look *l, int style)
{
    const capk_font *f = style & MONO ? l->f->mono : l->f->text[style & (BOLD | ITALIC)];
    return f ? f : l->f->text[0];
}

static int size_of(const look *l, int heading, int style)
{
    static const int percent[7] = { 100, 160, 140, 120, 110, 100, 100 };
    int px = l->px * percent[heading < 7 ? heading : 0] / 100;
    if (style & SMALL) px = px * 85 / 100;
    if (style & MONO) px = px * 88 / 100;
    if (style & (SUPER | SUB)) px = px * 70 / 100;
    return px > 1 ? px : 1;
}

static const run *run_at(layout *y, int at)
{
    const doc *d = y->t->d;
    while (y->r > 0 && d->r[y->r].at > at) y->r--;
    while (y->r + 1 < d->nr && d->r[y->r + 1].at <= at) y->r++;
    return &d->r[y->r];
}

static int pic_at(const doc *d, int at)         /* the picture whose object is at byte at, or -1 */
{
    int lo = 0, hi = d->npics;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (d->pic[mid].at < at) lo = mid + 1; else hi = mid;
    }
    return lo < d->npics && d->pic[lo].at == at ? lo : -1;
}

/* the size pictures take: their pixels as 1/160 inch each, shrunk to fit the page */
static void measure(layout *y)
{
    const doc *d = y->t->d;
    const look *l = &y->t->l;
    for (int i = 0; i < d->npics; i++) {
        int w = 0, h = 0, known = 0;
        for (size_t want = 4 << 10; want <= 256 << 10 && !known; want *= 64) {  /* a JPEG may have much before it */
            size_t n = 0;
            char *head = epub_picture(y->b, y->t->chapter, d->pic[i].src, want, &n);
            known = head && picture_size(head, n, &w, &h);
            free(head);
            if (n < want) break;                /* that was all of it */
        }
        if (known) {
            double s = l->dpi / 160.0;
            if (w * s > l->w) s = (double)l->w / w;
            if (h * s > l->h) s = (double)l->h / h;
            w = (int)(w * s);
            h = (int)(h * s);
        }
        y->pics[i][0] = w > 0 ? w : 0;          /* 0: left out */
        y->pics[i][1] = w > 0 ? (h > 0 ? h : 1) : 0;
    }
}

static piece *add_piece(layout *y, int from, int to, int x, const run *r)
{
    laid *t = y->t;
    if (!room((void **)&t->pc, t->npc, sizeof *t->pc)) { y->failed = 1; return NULL; }
    piece *q = &t->pc[t->npc++];
    *q = (piece){ from, to, x, size_of(&t->l, y->p->heading, r->style), 0, r->link, -1, 0, 0, r->style };
    if (r->style & SUPER) q->rise = q->px / 2;
    if (r->style & SUB) q->rise = -q->px / 4;
    return q;
}

static int text_width(const look *l, const char *s, int n, int style, int px)
{
    const capk_font *f = font_of(l, style);
    int64_t w = 0;
    for (const char *end = s + n; s < end; ) w += capk_font_step(f, px, &s, end);
    return (int)((w + 32) >> 6);
}

/* the text from from to to as a line whose box starts at x0 and is w wide */
static line *add_line(layout *y, int from, int to, int x0, int w)
{
    laid *t = y->t;
    const doc *d = t->d;
    const look *l = &t->l;
    if (!room((void **)&t->ln, t->nln, sizeof *t->ln)) { y->failed = 1; return NULL; }
    line *q = &t->ln[t->nln++];
    memset(q, 0, sizeof *q);
    q->from = from;
    q->piece = t->npc;
    q->heading = y->p->heading;
    while (to > from && d->text[to - 1] == ' ') to--;
    int x = 0, below = 0;
    for (int at = from; at < to; ) {
        const run *r = run_at(y, at);
        int end = r + 1 < d->r + d->nr && r[1].at < to ? r[1].at : to;
        int pic = pic_at(d, at), up, down;
        if (pic >= 0) {
            end = at + 3;
        } else {                                        /* up to the next picture */
            for (const char *s = d->text + at; d->npics && (s = memchr(s, *OBJECT, (size_t)(d->text + end - s))); s++)
                if (pic_at(d, (int)(s - d->text)) >= 0) { end = (int)(s - d->text); break; }
        }
        piece *p = add_piece(y, at, end, x, r);
        if (!p) return NULL;
        if (pic >= 0) {
            p->pic = pic;
            p->pic_w = y->pics[pic][0];
            p->pic_h = y->pics[pic][1];
            x += p->pic_w;
            up = p->pic_h;
            down = 0;
        } else {
            x += text_width(l, d->text + at, end - at, r->style, p->px);
            capk_font *f = (capk_font *)font_of(l, r->style);
            int lh = capk_font_line(f, p->px), lead = lh / 8;
            up = capk_font_ascent(f, p->px) + lead + (p->rise > 0 ? p->rise / 2 : 0);
            down = lh - capk_font_ascent(f, p->px) + lead / 2;
        }
        if (up > q->base) q->base = up;
        if (down > below) below = down;
        at = end;
    }
    if (!q->base) q->base = q->heading ? 0 : l->px;
    q->h = q->base + below;
    q->n = t->npc - q->piece;
    int shift = y->p->align == CENTER ? (w - x) / 2 : y->p->align == RIGHT ? w - x : 0;
    for (int i = q->piece; i < t->npc; i++) t->pc[i].x += x0 + (shift > 0 ? shift : 0);
    return q;
}

static int cjk(unsigned c)              /* no spaces between words: a line may end after any */
{
    return (c >= 0x2e80 && c < 0xa000) || (c >= 0xac00 && c < 0xd7a4) || (c >= 0xff00 && c < 0xff61);
}

static void lay_para(layout *y, const para *p)
{
    laid *t = y->t;
    const doc *d = t->d;
    const look *l = &t->l;
    int first = t->nln, step = l->px * 8 / 5;
    y->p = p;
    if (step * 8 > l->w / 2) step = l->w / 16;
    int x0 = p->depth * step, at = p->from, gap;
    const para *before = p > d->p ? p - 1 : NULL;
    if (p->tight) gap = 0;
    else if (p->heading || (before && before->heading)) gap = l->px;
    else if (p->indent && before && before->indent) gap = 0;
    else if (p->marker) gap = l->px / 4;
    else gap = l->px * 3 / 5;
    if (p->rule) {
        line *q = add_line(y, p->from, p->from, 0, l->w);
        if (q) { q->rule = 1; q->h = l->px; q->gap = gap / 2; }
        return;
    }
    int start = x0;                     /* of the first line: after a marker, or indented */
    if (p->marker) {
        int px = size_of(l, p->heading, 0);
        int w = text_width(l, d->text + at, p->marker, d->nr ? run_at(y, at)->style : 0, px);
        if (w > x0) start = w;
        at += p->marker;
    } else if (p->indent && !p->tight && p->align == LEFT) {
        start += l->px * 3 / 2;
    }
    while (at < p->to && !y->failed) {
        int x = at == p->from + p->marker ? start : x0, pos = at, stop = -1;
        int64_t w = 0, most = (int64_t)(l->w - x) * 64;
        while (pos < p->to) {
            const run *r = run_at(y, pos);
            const char *s = d->text + pos;
            int pic = *s == *OBJECT ? pic_at(d, pos) : -1;
            unsigned c = capk_utf8_next(&s);
            int64_t cw = pic >= 0 ? (int64_t)y->pics[pic][0] * 64 : 0;
            if (pic < 0) {                              /* and what makes one character with it */
                int end = r + 1 < d->r + d->nr && r[1].at < p->to ? r[1].at : p->to;
                s = d->text + pos;
                cw = capk_font_step(font_of(l, r->style), size_of(l, p->heading, r->style), &s, d->text + end);
            }
            int next = (int)(s - d->text);
            if (c != ' ' && w + cw > most && pos > at) break;
            if (pic >= 0 && pos > at) stop = pos;       /* a line may also end before a picture */
            w += cw;
            pos = next;
            if (c == ' ' || pic >= 0 || cjk(c) || c == 0x2014 || c == 0x2013 ||
                (c == '-' && pos < p->to && d->text[pos] != ' ' && pos - 1 > at)) stop = pos;
        }
        if (pos < p->to && stop > at) pos = stop;
        line *q = add_line(y, at, pos, x, l->w - x);
        if (!q) return;
        at = pos;
        while (at < p->to && !p->pre && d->text[at] == ' ') at++;
    }
    if (t->nln == first) return;
    line *q = &t->ln[first];
    q->gap = gap;
    q->first = t->nln - first > 1;
    q->new_page = p->new_page;
    if (p->marker) {                    /* ahead of the first line's text, in its style */
        int px = size_of(l, p->heading, 0), style = q->n ? t->pc[q->piece].style & (BOLD | ITALIC) : 0;
        int w = text_width(l, d->text + p->from, p->marker, style, px);
        int put = q->piece + q->n;      /* its piece follows the line's own */
        if (!room((void **)&t->pc, t->npc, sizeof *t->pc)) { y->failed = 1; return; }
        memmove(t->pc + put + 1, t->pc + put, (size_t)(t->npc++ - put) * sizeof *t->pc);
        t->pc[put] = (piece){ p->from, p->from + p->marker, start - w, px, 0, -1, -1, 0, 0, (uint8_t)style };
        for (int i = first + 1; i < t->nln; i++) t->ln[i].piece++;
        t->ln[first].n++;
        t->ln[first].from = p->from;
    }
}

/* lines into pages: no heading last on a page, nor the first line of a paragraph alone */
static int paginate(laid *t)
{
    for (int at = 0; at < t->nln || !t->npg; ) {
        if (!room((void **)&t->pg, t->npg, sizeof *t->pg)) return 0;
        int y = 0, i = at;
        for (; i < t->nln; i++) {
            line *q = &t->ln[i];
            if (i > at && q->new_page) break;
            int top = y + (i > at ? q->gap : 0);
            if (i > at && top + q->h > t->l.h) break;
            q->y = top;
            y = top + q->h;
        }
        if (i < t->nln && !t->ln[i].new_page) {
            int k = i;
            while (k > at + 1 && (t->ln[k - 1].heading || t->ln[k - 1].first)) k--;
            if (!t->ln[at].heading || k > at + 1) i = k;
        }
        t->pg[t->npg++] = (leaf){ at, i - at, at < t->nln ? t->ln[at].from : 0 };
        at = i;
    }
    return 1;
}

laid *lay_out(const epub *b, int chapter, const look *l)
{
    laid *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->l = *l;
    t->chapter = chapter;
    t->d = epub_chapter(b, chapter);
    layout y = { .t = t, .b = b };
    if (t->d) y.pics = calloc((size_t)t->d->npics + 1, sizeof *y.pics);
    if (!y.pics || l->w < 1 || l->h < 1) { free(y.pics); laid_free(t); return NULL; }
    measure(&y);
    for (int i = 0; i < t->d->np && !y.failed; i++) lay_para(&y, &t->d->p[i]);
    free(y.pics);
    if (y.failed || !paginate(t)) { laid_free(t); return NULL; }
    return t;
}

void laid_free(laid *t)
{
    if (!t) return;
    doc_free(t->d);
    free(t->pc);
    free(t->ln);
    free(t->pg);
    free(t);
}

int laid_page(const laid *t, int at)
{
    int lo = 0, hi = t->npg - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (t->pg[mid].from <= at) lo = mid; else hi = mid - 1;
    }
    return lo;
}

/* bytes from to to of the text, 0-terminated, for the font functions; cut to what fits */
static const char *cut(char *buf, size_t size, const doc *d, int from, int to)
{
    size_t n = to > from ? (size_t)(to - from) : 0;
    if (n > size - 1) n = size - 1;
    memcpy(buf, d->text + from, n);
    buf[n] = 0;
    return buf;
}

void laid_draw(capk_canvas *c, const laid *t, int i, int x, int y, const inks *k, int from, int to,
               const capk_canvas *(*picture)(void *user, const char *src, int w, int h), void *user)
{
    const doc *d = t->d;
    char s[2048];                               /* longer than any line of a style */
    if (i < 0 || i >= t->npg) return;
    for (const line *q = t->ln + t->pg[i].line, *end = q + t->pg[i].n; q < end; q++) {
        int top = y + q->y;
        if (q->rule) {
            int w = t->l.w / 3, thin = t->l.px / 16 > 1 ? t->l.px / 16 : 1;
            capk_rect(c, x + (t->l.w - w) / 2, top + q->h / 2, w, thin, k->dim);
        }
        for (const piece *p = t->pc + q->piece, *last = p + q->n; p < last; p++) {
            if (p->pic >= 0) {
                if (!p->pic_w) continue;
                const capk_canvas *img = picture ? picture(user, d->pic[p->pic].src, p->pic_w, p->pic_h) : NULL;
                if (img) capk_image_draw(c, img, x + p->x, top + q->base - p->pic_h, p->pic_w, p->pic_h);
                continue;
            }
            capk_font *f = (capk_font *)font_of(&t->l, p->style);
            if (to > p->from && from < p->to) {
                int a = from > p->from ? from : p->from, b = to < p->to ? to : p->to;
                int x0 = capk_font_width(f, p->px, cut(s, sizeof s, d, p->from, a));
                int w = capk_font_width(f, p->px, cut(s, sizeof s, d, a, b));
                capk_rect(c, x + p->x + x0, top, w, q->h, k->mark);
            }
            capk_font_text(c, f, x + p->x, top + q->base - p->rise - capk_font_ascent(f, p->px), p->px,
                           p->link >= 0 ? k->link : k->ink, cut(s, sizeof s, d, p->from, p->to));
        }
    }
}

int laid_link(const laid *t, int i, int x, int y, int slop)
{
    char s[2048];
    int best = -1, near = slop + 1;
    if (i < 0 || i >= t->npg) return -1;
    for (const line *q = t->ln + t->pg[i].line, *end = q + t->pg[i].n; q < end; q++)
        for (const piece *p = t->pc + q->piece, *last = p + q->n; p < last; p++) {
            if (p->link < 0) continue;
            int w = p->pic >= 0 ? p->pic_w
                  : capk_font_width((capk_font *)font_of(&t->l, p->style), p->px, cut(s, sizeof s, t->d, p->from, p->to));
            int dx = x < p->x ? p->x - x : x > p->x + w ? x - p->x - w : 0;
            int dy = y < q->y ? q->y - y : y > q->y + q->h ? y - q->y - q->h : 0;
            int far = dx > dy ? dx : dy;
            if (far < near) { near = far; best = p->link; }
        }
    return best;
}
