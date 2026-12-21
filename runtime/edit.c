/* capk text editing: a cursor and a selection in an app's text, moved by touch and by keys.
 * A long press selects a word and goes on to whole words as the finger moves; two handles then
 * set either end, and a small menu cuts, copies and pastes. A tap places the cursor. The
 * on-screen keyboard (jni.c) types into the same text. For most apps it lays the text out and
 * draws it too; one with a layout of its own gives its rows and does the rest here. */
#include "capk.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define LONG_MS 400                     /* until a press is a long one, as Android's */
#define AGAIN_MS 80                     /* a finger held past the edge scrolls a row this often */

static int low(const capk_edit *e) { return e->cur < e->sel ? e->cur : e->sel; }
static int high(const capk_edit *e) { return e->cur > e->sel ? e->cur : e->sel; }

/* ------------------------------------------------------------------ places in the text */

static int next_char(const capk_edit *e, int at) { return (int)capk_char_next(e->text, (size_t)at); }
static int prev_char(const capk_edit *e, int at)
{
    return at > 0 ? (int)capk_char_start(e->text, (size_t)at - 1) : 0;
}
static int line_end(const capk_edit *e, int at) { return at + (int)strcspn(e->text + at, "\n"); }
static int line_start(const capk_edit *e, int at)       /* past the line's mark, if it has one */
{
    while (at > 0 && e->text[at - 1] != '\n') at--;
    return at + (e->mark ? e->mark(at) : 0);
}

/* the nearest place to at where the cursor can be */
static int snap(const capk_edit *e, int at)
{
    int len = (int)strlen(e->text);
    at = at < 0 ? 0 : at > len ? len : (int)capk_char_start(e->text, (size_t)at);
    int start = line_start(e, at);
    return at < start ? start : at;
}
static int left_of(const capk_edit *e, int at)
{
    if (at > line_start(e, at)) return prev_char(e, at);
    while (at > 0 && e->text[at - 1] != '\n') at--;     /* before the mark */
    return at > 0 ? at - 1 : snap(e, 0);
}
static int right_of(const capk_edit *e, int at) { return snap(e, next_char(e, at)); }

/* what a character is to a long press: 0 space, 1 punctuation, 2 a part of a word, 3 an emoji, and in
   text without spaces 4 to 6: a Chinese character, hiragana, katakana, whose runs are about words */
static int kind(const capk_edit *e, int at)
{
    const char *p = e->text + at;
    if (!*p) return 0;
    unsigned cp = capk_utf8_next(&p);
    if (cp <= ' ' || cp == 0xa0) return 0;
    if (cp >= 0x20000) return 4;
    if (cp >= 0x1f000) return 3;
    if ((cp >= 0x3001 && cp <= 0x3004) || (cp >= 0x3008 && cp <= 0x3020) || cp == 0x30fb || (cp >= 0xff01 && cp <= 0xff0f)) return 1;
    if ((cp >= 0x3400 && cp <= 0x9fff) || cp == 0x3005) return 4;
    if (cp >= 0x3040 && cp <= 0x30ff) return cp < 0x30a0 ? 5 : 6;
    if (cp >= 0x80) return cp >= 0x2010 && cp <= 0x205e && cp != 0x2019 ? 1 : 2;
    return (cp >= '0' && cp <= '9') || ((cp | 32) >= 'a' && (cp | 32) <= 'z') || cp == '_' || cp == '\'' ? 2 : 1;
}

/* the word at at, or that ends there, or one emoji, or else the punctuation; from == to: none of them.
   x is where the finger is: with an emoji or no space on either side of at, it is on the one or the other */
static void word_at(const capk_edit *e, int at, float x, int *from, int *to)
{
    int start = line_start(e, at), before = at > start ? kind(e, prev_char(e, at)) : 0, here = kind(e, at);
    int k = before > here ? before : here, left = before && (!here || x < (float)capk_edit_place(e, at).x);
    if (k >= 3) k = left ? before : here;
    *from = *to = at;
    if (!k) return;
    if (k == 3) {
        *from = left ? prev_char(e, at) : at;
        *to = next_char(e, *from);
        return;
    }
    while (*from > start && kind(e, prev_char(e, *from)) == k) *from = prev_char(e, *from);
    while (kind(e, *to) == k) *to = next_char(e, *to);
}

/* ------------------------------------------------------------------ rows */

void capk_edit_row(capk_edit *e, capk_row r)
{
    if (e->nrows == e->cap) {
        capk_row *more = realloc(e->rows, (size_t)(e->cap + 64) * sizeof *more);
        if (!more) return;
        e->rows = more;
        e->cap += 64;
    }
    e->rows[e->nrows++] = r;
}

/* the cursor and the selection kept inside the text, which the app may have changed */
static void settle(capk_edit *e)
{
    e->cur = snap(e, e->cur);
    e->sel = snap(e, e->sel);
}

static int one_line(const capk_edit *e) { return e->enter != NULL; }

static void lay_out(capk_app *a, capk_edit *e)
{
    settle(e);
    if (e->layout) { e->layout(a); return; }
    capk_box b = e->box(a);
    int w = b.w - capk_dp(a, 2), lh = capk_font_line(e->font, e->px), y = 0;
    e->nrows = 0;
    for (int at = 0; ; at++) {
        int end = one_line(e) ? (int)strlen(e->text) : line_end(e, at);
        do {
            int to = one_line(e) ? end : capk_font_break(e->font, e->px, w, e->text, at, end);
            capk_edit_row(e, (capk_row){ at, to, 0, y, e->px });
            y += lh;
            at = to;
        } while (at < end);
        if (!e->text[at]) break;
    }
    e->x = b.x - e->scroll_x;
    e->y = one_line(e) ? b.y + (b.h - lh) / 2 : b.y - e->scroll_y;
}

static int row_of(const capk_edit *e, int at)           /* a row's to is the next one's, if it wraps */
{
    int i = e->nrows - 1;
    while (i > 0 && e->rows[i].from > at) i--;
    return i;
}
static int row_h(const capk_edit *e, const capk_row *r) { return capk_font_line(e->font, r->px); }

/* from the row's left to the character at at */
static int row_x(const capk_edit *e, const capk_row *r, int at)
{
    int64_t pen = 0;
    for (const char *s = e->text + r->from; s < e->text + at; )
        pen += capk_font_step(e->font, r->px, &s, e->text + at);
    return (int)((pen + 32) >> 6);
}
capk_box capk_edit_place(const capk_edit *e, int at)
{
    capk_box b = { 0, 0, 0, 0 };
    if (!e->nrows) return b;
    const capk_row *r = &e->rows[row_of(e, at)];
    b.x = e->x + r->x + row_x(e, r, at);
    b.y = e->y + r->y;
    b.h = row_h(e, r);
    return b;
}

/* the place in row i nearest to x; a wrapped row's end is the next one's start */
static int at_x(const capk_edit *e, int i, float x)
{
    const capk_row *r = &e->rows[i];
    int wraps = i + 1 < e->nrows && r->to == r[1].from, best = r->from;
    int64_t pen = 0;
    x -= (float)(e->x + r->x);
    float near = fabsf(x);
    for (const char *s = e->text + r->from; s < e->text + r->to; ) {
        pen += capk_font_step(e->font, r->px, &s, e->text + r->to);
        int at = (int)(s - e->text);
        float d = fabsf(x - (float)pen / 64);
        if (d >= near || (wraps && at >= r->to)) break;
        near = d;
        best = at;
    }
    return best;
}

int capk_edit_at(capk_app *a, capk_edit *e, float x, float y)
{
    lay_out(a, e);
    int best = 0, end = (int)strlen(e->text);
    float near = 1e9f;
    if (!e->nrows) return 0;
    for (int i = 0; i < e->nrows; i++) {
        float top = (float)(e->y + e->rows[i].y), low_y = top + (float)row_h(e, &e->rows[i]);
        float d = y < top ? top - y : y > low_y ? y - low_y : 0;
        if (d < near) { near = d; best = i; }
    }
    if (best == e->nrows - 1 && !one_line(e)            /* well below it all: the end */
        && y > (float)(e->y + e->rows[best].y) + 1.5f * (float)row_h(e, &e->rows[best])) return end;
    return at_x(e, best, x);
}

/* ------------------------------------------------------------------ changes */

void capk_edit_select(capk_app *a, capk_edit *e, int from, int to)
{
    e->sel = snap(e, from);
    e->cur = snap(e, to);
    e->follow = 1;
    e->menu = 0;
    capk_redraw(a);
}

/* the bytes from..to replaced by what was typed, or pasted; the cursor goes after it */
static void put(capk_app *a, capk_edit *e, int from, int to, const char *s, int pasted)
{
    e->menu = 0;
    e->follow = 1;
    capk_redraw(a);
    if (e->replace) { e->replace(a, from, to, s, pasted); return; }
    char *part = malloc(strlen(s) + 1);
    if (!part) return;
    int k = 0, enter = 0;
    for (; *s && !enter; s++) {
        if (*s == '\n' && one_line(e) && !pasted) enter = 1;
        else if (*s == '\n' && one_line(e)) { if (!e->address) part[k++] = ' '; }
        else if (*s != '\r') part[k++] = *s;
    }
    part[k] = 0;
    if (from < to || k) {
        if (capk_splice(e->text, e->size, from, to, part) < 0) {
            capk_toast(a, "There is no room for that");
        } else {
            e->cur = e->sel = from + k;
            if (e->changed) e->changed(a);
        }
    }
    free(part);
    if (enter) e->enter(a);
}
void capk_edit_insert(capk_app *a, capk_edit *e, const char *s) { put(a, e, low(e), high(e), s, 0); }

static int copy(capk_app *a, const capk_edit *e)
{
    char *s = strndup(e->text + low(e), (size_t)(high(e) - low(e)));
    int bad = !s || capk_clipboard_set(a, s);
    free(s);
    if (bad) capk_toast(a, "Copying failed");
    return bad ? -1 : 0;
}

void capk_edit_do(capk_app *a, capk_edit *e, int what)
{
    if (what == CAPK_ALL) {
        capk_edit_select(a, e, 0, (int)strlen(e->text));
        e->follow = 0;                  /* the text stays where it is */
        e->menu = 1;
    } else if (what == CAPK_PASTE) {
        char *s = capk_clipboard_get(a);
        if (s && *s) put(a, e, low(e), high(e), s, 1);
        else { capk_toast(a, "Nothing to paste"); e->menu = 0; capk_redraw(a); }
        free(s);
    } else if (e->cur != e->sel && !copy(a, e)) {
        if (what == CAPK_CUT) put(a, e, low(e), high(e), "", 0);
        else capk_edit_select(a, e, high(e), high(e));
    }
}

/* ------------------------------------------------------------------ the on-screen keyboard (jni.c) */

/* it sees the lines that the cursor and the selection are in, without the first one's mark */
const char *capk__edit_text(capk_edit *e, int *len, int *cur, int *sel)
{
    settle(e);
    int from = line_start(e, low(e));
    *len = line_end(e, high(e)) - from;
    *cur = e->cur - from;
    *sel = e->sel - from;
    return e->text + from;
}
void capk__edit_typed(capk_app *a, capk_edit *e, int from, int to, const char *s, int cur, int sel)
{
    int start = line_start(e, low(e));
    if (from < to || *s) put(a, e, start + from, start + to, s, 0);
    if (!strchr(s, '\n')) capk_edit_select(a, e, start + sel, start + cur);      /* after enter, where that put it */
}

/* ------------------------------------------------------------------ drawing */

/* the part of c that b covers, as a canvas of its own: what is drawn on it stays in b */
static capk_canvas part_of(const capk_canvas *c, capk_box *b)
{
    int x0 = b->x > 0 ? b->x : 0, y0 = b->y > 0 ? b->y : 0;
    int x1 = b->x + b->w < c->w ? b->x + b->w : c->w, y1 = b->y + b->h < c->h ? b->y + b->h : c->h;
    capk_canvas p = { c->px, 0, 0, c->stride };
    if (x1 > x0 && y1 > y0) { p.px += y0 * c->stride + x0; p.w = x1 - x0; p.h = y1 - y0; }
    b->x = x0;
    b->y = y0;
    return p;
}

static void tint(capk_canvas *c, int x0, int y0, int x1, int y1, uint32_t color)        /* a third of color */
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            uint32_t *p = &c->px[y * c->stride + x], out = 0;
            for (int s = 0; s < 24; s += 8) out |= ((*p >> s & 255) * 2 + (color >> s & 255)) / 3 << s;
            *p = out | 0xff000000u;
        }
}

void capk_edit_under(capk_app *a, capk_canvas *c, const capk_edit *e, uint32_t color)
{
    if (capk__access) capk__access->field(c, e->box(a), (capk_edit *)e);
    capk_box b = e->box(a);
    capk_canvas in = part_of(c, &b);
    int lo = low(e), hi = high(e);
    if (lo == hi) return;
    for (int i = 0; i < e->nrows; i++) {
        const capk_row *r = &e->rows[i];
        if (r->to < lo || r->from >= hi) continue;
        int x = e->x + r->x - b.x, y = e->y + r->y - b.y, h = row_h(e, r);
        if (y + h < 0 || y > in.h) continue;
        int x0 = x + row_x(e, r, lo > r->from ? lo : r->from), x1 = x + row_x(e, r, hi < r->to ? hi : r->to);
        if (hi > r->to && e->text[r->to] == '\n') x1 += r->px / 3;      /* the newline, selected too */
        tint(&in, x0, y, x1, y + h, color);
    }
}

void capk_edit_draw(capk_app *a, capk_canvas *c, capk_edit *e, uint32_t ink, uint32_t accent, int cursor)
{
    capk_box b = e->box(a);
    lay_out(a, e);
    if (b.h != e->seen_h && a->keyboard_up) e->follow = 1;       /* it came up: keep the cursor in sight */
    e->seen_h = b.h;
    int cw = capk_dp(a, 2), all_h = 0, all_w = 0;
    if (e->nrows) {
        const capk_row *end = &e->rows[e->nrows - 1], *r = &e->rows[row_of(e, e->cur)];
        int x = row_x(e, r, e->cur), h = row_h(e, r), room = one_line(e) ? e->px : 0;
        all_h = end->y + row_h(e, end);
        all_w = one_line(e) ? row_x(e, end, end->to) + cw : 0;
        if (e->follow) {                /* in one line, with a little of what is beside it */
            if (r->y + h - e->scroll_y > b.h) e->scroll_y = r->y + h - b.h;
            if (r->y < e->scroll_y) e->scroll_y = r->y;
            if (x + cw + room - e->scroll_x > b.w) e->scroll_x = x + cw + room - b.w;
            if (x - room < e->scroll_x) e->scroll_x = x - room;
        }
    }
    e->follow = 0;
    if (e->scroll_y > all_h - b.h) e->scroll_y = all_h - b.h;
    if (e->scroll_x > all_w - b.w) e->scroll_x = all_w - b.w;
    if (e->scroll_y < 0 || one_line(e)) e->scroll_y = 0;
    if (e->scroll_x < 0) e->scroll_x = 0;
    e->x = b.x - e->scroll_x;
    if (!one_line(e)) e->y = b.y - e->scroll_y;

    capk_edit_under(a, c, e, accent);
    capk_box at = capk_edit_place(e, e->cur), in = b;
    capk_canvas p = part_of(c, &in);
    for (int i = 0; i < e->nrows; i++) {
        const capk_row *r = &e->rows[i];
        int y = e->y + r->y - in.y;
        if (y + 2 * at.h < 0 || y > p.h) continue;
        char *s = strndup(e->text + r->from, (size_t)(r->to - r->from));
        if (s) capk_font_text(&p, e->font, e->x - in.x, y, r->px, ink, s);
        free(s);
    }
    if (cursor && e->cur == e->sel) capk_rect(&p, at.x - in.x, at.y - in.y, cw, at.h, accent);
}

/* a handle hangs from its end of the selection: a disc with a corner up to the text */
static int handle_r(const capk_app *a) { return capk_dp(a, 10); }
static int handle(capk_app *a, const capk_edit *e, int end, capk_box *b)        /* 0: it is out of sight */
{
    capk_box v = e->box(a), at = capk_edit_place(e, end ? high(e) : low(e));
    int d = 2 * handle_r(a), y = at.y + at.h;
    *b = (capk_box){ end ? at.x : at.x - d, y, d, d };
    return e->cur != e->sel && y > v.y && y <= v.y + v.h + capk_dp(a, 4) && at.x >= v.x - 1 && at.x <= v.x + v.w + 1;
}

static const char *const item_name[] = { "CUT", "COPY", "PASTE", "ALL" };
static int items(capk_app *a, const capk_edit *e, capk_box *panel, capk_box *box, int *what)
{
    int n = 0, w = 0, pad = capk_dp(a, 12), s = capk_dp(a, 2.5f), h = capk_dp(a, 44);
    int all = low(e) <= snap(e, 0) && !e->text[high(e)];
    if (!e->menu || !e->nrows) return 0;
    for (int i = CAPK_CUT; i <= CAPK_ALL; i++) {
        if ((i == CAPK_CUT || i == CAPK_COPY) && e->cur == e->sel) continue;
        if (i == CAPK_ALL && all) continue;
        box[n] = (capk_box){ w, 0, capk_text_width(s, item_name[i]) + 2 * pad, h };
        w += box[n].w;
        what[n++] = i;
    }
    /* over the selection, or else under it and its handles, or in the middle */
    capk_box from = capk_edit_place(e, low(e)), to = capk_edit_place(e, high(e)), in = capk_safe(a), v = e->box(a);
    int gap = capk_dp(a, 8), x = (from.y == to.y ? (from.x + to.x) / 2 : v.x + v.w / 2) - w / 2, y = from.y - h - gap;
    if (y < in.y) y = to.y + to.h + 2 * handle_r(a) + gap;
    if (y < in.y || y + h > capk_bottom(a)) y = v.y + (v.h - h) / 2;
    if (x + w > in.x + in.w - gap) x = in.x + in.w - gap - w;
    if (x < in.x + gap) x = in.x + gap;
    for (int i = 0; i < n; i++) { box[i].x += x; box[i].y = y; }
    *panel = (capk_box){ x, y, w, h };
    return n;
}

void capk_edit_over(capk_app *a, capk_canvas *c, const capk_edit *e, uint32_t accent)
{
    static const char *const ends[] = { "SELECTION START", "SELECTION END" };
    static const char *const labels[] = { "MENU CUT", "MENU COPY", "MENU PASTE", "MENU ALL" };
    capk_box b, box[4];
    int what[4], r = handle_r(a);
    for (int i = 0; i < 2; i++) {
        if (!handle(a, e, i, &b)) continue;
        capk_circle(c, b.x + r, b.y + r, r, accent);
        capk_rect(c, i ? b.x : b.x + r, b.y, r, r, accent);
        capk__ui_note(b, ends[i]);
        capk_access(c, b, CAPK_PICTURE, i ? "End of the selection" : "Start of the selection");
    }
    int n = items(a, e, &b, box, what), line = capk_dp(a, 1);
    if (!n) return;
    capk_rect(c, b.x - line, b.y - line, b.w + 2 * line, b.h + 2 * line, RGB(120, 124, 134));
    capk_rect(c, b.x, b.y, b.w, b.h, RGB(56, 59, 66));
    for (int i = 0; i < n; i++) {
        if (i) capk_rect(c, box[i].x, b.y + b.h / 4, line, b.h / 2, RGB(120, 124, 134));
        capk_text_center(c, box[i], capk_dp(a, 2.5f), RGB(255, 255, 255), item_name[what[i]]);
        capk__ui_note(box[i], labels[what[i]]);
        capk_access(c, box[i], CAPK_BUTTON, NULL);
    }
}

/* ------------------------------------------------------------------ touch */

/* what the finger is doing: nothing here, pressing the text (a tap, a long press or a drag),
   scrolling it, dragging an end of the selection, selecting word after word, or it did all it
   is to do when it came down */
enum { NOTHING, PRESS, SCROLL, END, WORDS, DONE };
static struct {
    int what;
    capk_app *a;
    capk_edit *e;
    float x0, y0, x, y;                 /* where it came down, and where it is */
    float dx, dy;                       /* END: from the finger to the text it drags over */
    int from, to;                       /* WORDS: the first word */
    capk_timer timer;
} touch;

static void drag_on(void)               /* the selection goes to where the finger is */
{
    capk_edit *e = touch.e;
    int cur = e->cur, sel = e->sel;
    if (touch.what == END) {
        int at = capk_edit_at(touch.a, e, touch.x + touch.dx, touch.y + touch.dy);
        if (at != sel) cur = at;        /* never down to nothing */
    } else {
        int from, to;
        word_at(e, capk_edit_at(touch.a, e, touch.x, touch.y), touch.x, &from, &to);
        if (from < touch.from) { sel = touch.to; cur = from; }
        else { sel = touch.from; cur = to > touch.to ? to : touch.to; }
    }
    if (cur != e->cur || sel != e->sel) capk_edit_select(touch.a, e, sel, cur);
}

static void on_again(void *data)
{
    (void)data;
    if (touch.what != END && touch.what != WORDS) return;
    drag_on();
    capk_timer_start(&touch.timer, AGAIN_MS, on_again, NULL);
}

static void on_long(void *data)
{
    (void)data;
    capk_edit *e = touch.e;
    if (touch.what != PRESS) return;
    int at = capk_edit_at(touch.a, e, touch.x0, touch.y0);
    if (!e->nrows) return;
    word_at(e, at, touch.x0, &touch.from, &touch.to);
    capk_edit_select(touch.a, e, touch.from, touch.to);
    touch.what = touch.from == touch.to ? DONE : WORDS;
    if (touch.what == DONE) e->menu = 1;                /* nothing there to select: to paste */
    else capk_timer_start(&touch.timer, AGAIN_MS, on_again, NULL);
}

static void let_go(void)
{
    capk_timer_stop(&touch.timer);
    touch.what = NOTHING;
}

static int come_down(capk_app *a, capk_edit *e, float x, float y)
{
    capk_box b, box[4];
    int what[4], n = items(a, e, &b, box, what);
    let_go();
    touch.a = a;
    touch.e = e;
    touch.x0 = touch.x = x;
    touch.y0 = touch.y = y;
    for (int i = 0; i < n; i++)
        if (capk_inside(box[i], x, y)) {
            capk_edit_do(a, e, what[i]);
            touch.what = DONE;
            return 1;
        }
    float near = (float)capk_dp(a, 24);                 /* easier to hit than it looks */
    for (int i = 0; i < 2; i++) {
        if (!handle(a, e, i, &b)) continue;
        float d = hypotf((float)(b.x + b.w / 2) - x, (float)(b.y + b.h / 2) - y);
        if (d > near || y < (float)(b.y - capk_dp(a, 4))) continue;     /* not on the text above it */
        near = d;
        int lo = low(e), hi = high(e);
        e->cur = i ? hi : lo;
        e->sel = i ? lo : hi;
        capk_box at = capk_edit_place(e, e->cur);
        touch.dx = (float)at.x - x;
        touch.dy = (float)(at.y + at.h / 2) - y;
        touch.what = END;
    }
    if (touch.what == END) {
        e->menu = 0;
        capk_redraw(a);
        capk_timer_start(&touch.timer, AGAIN_MS, on_again, NULL);
        return 1;
    }
    if (!capk_inside(e->box(a), x, y)) {
        if (e->menu) { e->menu = 0; capk_redraw(a); }
        return 0;
    }
    touch.what = PRESS;
    capk_timer_start(&touch.timer, LONG_MS, on_long, NULL);
    return !e->layout;
}

static int on_motion(capk_app *a, capk_edit *e, const AInputEvent *ev)
{
    int action = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(ev, 0), y = AMotionEvent_getY(ev, 0);
    if (action == AMOTION_EVENT_ACTION_DOWN) return come_down(a, e, x, y);
    if (touch.what == NOTHING || touch.e != e) return 0;
    int mine = !e->layout || touch.what != PRESS;       /* else the app sees a press too */
    if (action == AMOTION_EVENT_ACTION_POINTER_DOWN && touch.what == PRESS) {
        let_go();
    } else if (action == AMOTION_EVENT_ACTION_MOVE) {
        float by = y - touch.y;
        touch.x = x;
        touch.y = y;
        if (touch.what == PRESS && hypotf(x - touch.x0, y - touch.y0) > (float)capk_dp(a, 8)) {
            let_go();
            if (!e->layout) touch.what = SCROLL;
        } else if (touch.what == SCROLL && !one_line(e)) {
            e->scroll_y -= (int)lroundf(by);
            capk_redraw(a);
        } else if (touch.what == END || touch.what == WORDS) {
            drag_on();
        }
    } else if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
        int was = touch.what;
        let_go();
        if (was == END || was == WORDS) {
            e->menu = 1;
            capk_redraw(a);
        } else if (was == PRESS && action == AMOTION_EVENT_ACTION_UP && !e->layout) {
            int at = capk_edit_at(a, e, x, y);
            capk_edit_select(a, e, at, at);
            if (!a->keyboard_up) capk_keyboard(a, 1, e);
        }
    }
    return mine;
}

/* ------------------------------------------------------------------ keys */

static int up_down(capk_app *a, capk_edit *e, int by)
{
    lay_out(a, e);
    int i = row_of(e, e->cur), k = i + by;
    if (k < 0 || !e->nrows) return 0;
    if (k >= e->nrows) return (int)strlen(e->text);
    return at_x(e, k, (float)capk_edit_place(e, e->cur).x);
}

static int on_key(capk_app *a, capk_edit *e, const AInputEvent *ev)
{
    int code = AKeyEvent_getKeyCode(ev), action = AKeyEvent_getAction(ev), some = e->cur != e->sel;
    let_go();
    if (code == AKEYCODE_BACK) {                        /* first it lets go of the selection */
        if (!some && !e->menu) return 0;
        if (action == AKEY_EVENT_ACTION_UP) capk_edit_select(a, e, e->cur, e->cur);
        return 1;
    }
    if (action != AKEY_EVENT_ACTION_DOWN) return 0;
    int meta = AKeyEvent_getMetaState(ev), shift = meta & AMETA_SHIFT_ON, to = -1;
    if (meta & AMETA_CTRL_ON) {
        int what = code == AKEYCODE_A ? CAPK_ALL : code == AKEYCODE_X ? CAPK_CUT : code == AKEYCODE_C ? CAPK_COPY
                 : code == AKEYCODE_V ? CAPK_PASTE : -1;
        if (what >= 0) {
            capk_edit_do(a, e, what);
            e->menu = 0;
            return 1;
        }
    }
    switch (code) {
    case AKEYCODE_DPAD_LEFT: to = some && !shift ? low(e) : left_of(e, e->cur); break;
    case AKEYCODE_DPAD_RIGHT: to = some && !shift ? high(e) : right_of(e, e->cur); break;
    case AKEYCODE_DPAD_UP: to = up_down(a, e, -1); break;
    case AKEYCODE_DPAD_DOWN: to = up_down(a, e, 1); break;
    case AKEYCODE_MOVE_HOME: to = line_start(e, e->cur); break;
    case AKEYCODE_MOVE_END: to = line_end(e, e->cur); break;
    }
    if (to >= 0) { capk_edit_select(a, e, shift ? e->sel : to, to); return 1; }
    if (code == AKEYCODE_DEL || code == AKEYCODE_FORWARD_DEL) {
        if (some) put(a, e, low(e), high(e), "", 0);
        else if (e->layout) return 0;                   /* it may have marks to think of */
        else if (code == AKEYCODE_DEL) put(a, e, prev_char(e, e->cur), e->cur, "", 0);
        else put(a, e, e->cur, next_char(e, e->cur), "", 0);
        return 1;
    }
    char u[5] = { 0 };
    int ch = code == AKEYCODE_ENTER || code == AKEYCODE_NUMPAD_ENTER ? '\n' : capk_key_char(a, ev);
    if (ch < 32 && ch != '\n') return 0;
    capk_utf8_put(u, (unsigned)ch);
    capk_edit_insert(a, e, u);
    return 1;
}

int capk_edit_input(capk_app *a, capk_edit *e, const AInputEvent *ev)
{
    int type = AInputEvent_getType(ev);
    return type == AINPUT_EVENT_TYPE_KEY ? on_key(a, e, ev) : type == AINPUT_EVENT_TYPE_MOTION ? on_motion(a, e, ev) : 0;
}
