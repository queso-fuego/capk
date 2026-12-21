/* A terminal without a screen or a shell: see vt.h. What it knows of xterm's sequences is what vi, less, top,
 * tmux and the like use; the rest is read over. See https://invisible-island.net/xterm/ctlseqs/ */
#include "vt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GROUND, ESCAPE, CSI, OSC, STRING, STRING_ESC, OSC_ESC };

static int clamp(int v, int least, int most) { return v < least ? least : v > most ? most : v; }

/* ------------------------------------------------------------------ how wide a character is */

typedef struct { uint32_t from, to; } range;
static const range none[] = {
    { 0x300, 0x36f }, { 0x483, 0x489 }, { 0x591, 0x5bd }, { 0x5bf, 0x5bf }, { 0x5c1, 0x5c2 }, { 0x5c4, 0x5c5 },
    { 0x5c7, 0x5c7 }, { 0x610, 0x61a }, { 0x64b, 0x65f }, { 0x670, 0x670 }, { 0x6d6, 0x6dc }, { 0x6df, 0x6e4 },
    { 0x6e7, 0x6e8 }, { 0x6ea, 0x6ed }, { 0xe31, 0xe31 }, { 0xe34, 0xe3a }, { 0xe47, 0xe4e }, { 0x1ab0, 0x1aff },
    { 0x1dc0, 0x1dff }, { 0x200b, 0x200f }, { 0x202a, 0x202e }, { 0x2060, 0x2064 }, { 0x20d0, 0x20f0 },
    { 0x302a, 0x302d }, { 0x3099, 0x309a }, { 0xfe00, 0xfe0f }, { 0xfe20, 0xfe2f }, { 0xfeff, 0xfeff },
    { 0xe0001, 0xe01ef },
};
static const range wide[] = {
    { 0x1100, 0x115f }, { 0x231a, 0x231b }, { 0x2329, 0x232a }, { 0x23e9, 0x23ec }, { 0x23f0, 0x23f0 },
    { 0x23f3, 0x23f3 }, { 0x25fd, 0x25fe }, { 0x2614, 0x2615 }, { 0x2648, 0x2653 }, { 0x267f, 0x267f },
    { 0x2693, 0x2693 }, { 0x26a1, 0x26a1 }, { 0x26aa, 0x26ab }, { 0x26bd, 0x26be }, { 0x26c4, 0x26c5 },
    { 0x26ce, 0x26ce }, { 0x26d4, 0x26d4 }, { 0x26ea, 0x26ea }, { 0x26f2, 0x26f3 }, { 0x26f5, 0x26f5 },
    { 0x26fa, 0x26fa }, { 0x26fd, 0x26fd }, { 0x2705, 0x2705 }, { 0x270a, 0x270b }, { 0x2728, 0x2728 },
    { 0x274c, 0x274c }, { 0x274e, 0x274e }, { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 },
    { 0x27b0, 0x27b0 }, { 0x27bf, 0x27bf }, { 0x2b1b, 0x2b1c }, { 0x2b50, 0x2b50 }, { 0x2b55, 0x2b55 },
    { 0x2e80, 0x303e }, { 0x3041, 0x3247 }, { 0x3250, 0x4dbf }, { 0x4e00, 0xa4cf }, { 0xa960, 0xa97f },
    { 0xac00, 0xd7a3 }, { 0xf900, 0xfaff }, { 0xfe10, 0xfe19 }, { 0xfe30, 0xfe6f }, { 0xff01, 0xff60 },
    { 0xffe0, 0xffe6 }, { 0x16fe0, 0x18dff }, { 0x1aff0, 0x1b2ff }, { 0x1f004, 0x1f004 }, { 0x1f0cf, 0x1f0cf },
    { 0x1f18e, 0x1f18e }, { 0x1f191, 0x1f19a }, { 0x1f200, 0x1f320 }, { 0x1f32d, 0x1f335 }, { 0x1f337, 0x1f37c },
    { 0x1f37e, 0x1f393 }, { 0x1f3a0, 0x1f3ca }, { 0x1f3cf, 0x1f3d3 }, { 0x1f3e0, 0x1f3f0 }, { 0x1f3f4, 0x1f3f4 },
    { 0x1f3f8, 0x1f43e }, { 0x1f440, 0x1f440 }, { 0x1f442, 0x1f4fc }, { 0x1f4ff, 0x1f53d }, { 0x1f54b, 0x1f54e },
    { 0x1f550, 0x1f567 }, { 0x1f57a, 0x1f57a }, { 0x1f595, 0x1f596 }, { 0x1f5a4, 0x1f5a4 }, { 0x1f5fb, 0x1f64f },
    { 0x1f680, 0x1f6c5 }, { 0x1f6cc, 0x1f6cc }, { 0x1f6d0, 0x1f6d2 }, { 0x1f6d5, 0x1f6d7 }, { 0x1f6dc, 0x1f6df },
    { 0x1f6eb, 0x1f6ec }, { 0x1f6f4, 0x1f6fc }, { 0x1f7e0, 0x1f7eb }, { 0x1f7f0, 0x1f7f0 }, { 0x1f90c, 0x1f93a },
    { 0x1f93c, 0x1f945 }, { 0x1f947, 0x1f9ff }, { 0x1fa70, 0x1faff }, { 0x20000, 0x3fffd },
};
static int in(const range *r, int n, uint32_t cp)
{
    int lo = 0;
    while (lo < n) {
        int mid = (lo + n) / 2;
        if (cp > r[mid].to) lo = mid + 1;
        else if (cp < r[mid].from) n = mid;
        else return 1;
    }
    return 0;
}
#define IN(table, cp) in(table, (int)(sizeof table / sizeof *table), cp)
int vt_width(unsigned cp) { return cp < 0x300 ? 1 : IN(none, cp) ? 0 : cp >= 0x1100 && IN(wide, cp) ? 2 : 1; }

/* ------------------------------------------------------------------ rows */

static int at(const vt_page *p, int y) { return ((p->first + y) % p->cap + p->cap) % p->cap; }
static vt_cell *cells(const vt_page *p, int cols, int y) { return p->cells + (size_t)at(p, y) * (size_t)cols; }
vt_cell *vt_row(const vt *t, int y) { return cells(&t->page[t->alt], t->cols, y); }
static uint8_t *wrap(const vt *t, int y) { const vt_page *p = &t->page[t->alt]; return &p->wrap[at(p, y)]; }
int vt_wraps(const vt *t, int y) { return *wrap(t, y); }
static int length(const vt_cell *c, int n)
{
    while (n && !(c[n - 1].ch & (VT_CHAR | VT_TAIL))) n--;
    return n;
}
int vt_length(const vt *t, int y) { return length(vt_row(t, y), t->cols); }

static int new_page(vt_page *p, int cols, int cap)
{
    *p = (vt_page){ .cells = calloc((size_t)cap * (size_t)cols, sizeof(vt_cell)), .wrap = calloc((size_t)cap, 1), .cap = cap };
    if (p->cells && p->wrap) return 0;
    free(p->cells);
    free(p->wrap);
    return -1;
}

/* empty cells in the pen's background */
static void erase(vt *t, int y, int from, int to)
{
    vt_cell *c = vt_row(t, y);
    if (from > 0 && from < to && c[from].ch & VT_TAIL) from--;          /* no half of a wide one stays */
    if (to < t->cols && to > from && c[to].ch & VT_TAIL) to++;
    for (int x = from; x < to; x++) c[x] = (vt_cell){ 0, 0, t->cur.pen.bg };
    if (to == t->cols && from < to) *wrap(t, y) = 0;
}
static void copy_row(vt *t, int to, int from)
{
    memcpy(vt_row(t, to), vt_row(t, from), (size_t)t->cols * sizeof(vt_cell));
    *wrap(t, to) = *wrap(t, from);
}

/* rows top..bottom go up by n, or down; what goes up off the top of the screen is history */
static void scroll_up(vt *t, int top, int bottom, int n)
{
    n = clamp(n, 0, bottom - top + 1);
    if (!t->alt && top == 0)
        for (; n > 0; n--) {
            vt_page *p = t->page;
            p->first = (p->first + 1) % p->cap;
            if (p->hist < p->cap - t->rows) p->hist++;
            t->total++;
            for (int y = t->rows - 1; y > bottom; y--) copy_row(t, y, y - 1);
            erase(t, bottom, 0, t->cols);
        }
    for (int y = top; n > 0 && y <= bottom; y++) {
        if (y + n <= bottom) copy_row(t, y, y + n);
        else erase(t, y, 0, t->cols);
    }
}
static void scroll_down(vt *t, int top, int bottom, int n)
{
    n = clamp(n, 0, bottom - top + 1);
    for (int y = bottom; n > 0 && y >= top; y--) {
        if (y - n >= top) copy_row(t, y, y - n);
        else erase(t, y, 0, t->cols);
    }
}

/* ------------------------------------------------------------------ as new, and at another size */

static void tabs(vt *t, int from) { for (int x = from; x < VT_MAX_COLS; x++) t->tab[x] = x % 8 == 0; }

static void soft_reset(vt *t)
{
    t->cur.pen = (vt_cell){ 0 };
    t->cur.origin = t->cur.set = t->cur.line[0] = t->cur.line[1] = 0;
    t->top = 0;
    t->bottom = t->rows - 1;
    t->hidden = t->shape = t->reverse = t->insert = t->newline = t->app_cursor = 0;
    t->wraps = 1;
}

void vt_reset(vt *t)
{
    t->alt = 1;
    soft_reset(t);
    for (int s = 1; s >= 0; s--) {
        t->alt = s;
        for (int y = 0; y < t->rows; y++) erase(t, y, 0, t->cols);
    }
    t->brackets = t->focus = t->mouse = t->sgr = 0;
    t->cur = t->saved[0] = t->saved[1] = (vt_cursor){ 0 };
    t->state = GROUND;
    t->need = 0;
    t->last = 0;
    *t->title = 0;
    tabs(t, 0);
}

int vt_open(vt *t, int cols, int rows)
{
    t->cols = clamp(cols, 2, VT_MAX_COLS);
    t->rows = clamp(rows, 1, VT_MAX_ROWS);
    if (new_page(&t->page[0], t->cols, t->rows + VT_HISTORY)) return -1;
    if (new_page(&t->page[1], t->cols, t->rows)) { free(t->page[0].cells); free(t->page[0].wrap); return -1; }
    vt_reset(t);
    return 0;
}

void vt_free(vt *t)
{
    for (int i = 0; i < 2; i++) { free(t->page[i].cells); free(t->page[i].wrap); }
    *t = (vt){ 0 };
}

/* a row's cells, without what cannot be seen at its end: a shell writes spaces over the rest of its line */
static int seen(const vt_cell *c, int n)
{
    while (n && !c[n - 1].bg && (!(c[n - 1].ch & ~(uint32_t)(VT_BOLD | VT_DIM | VT_ITALIC)) ||
                                 (c[n - 1].ch & ~(uint32_t)(VT_BOLD | VT_DIM | VT_ITALIC)) == ' ')) n--;
    return n;
}

/* The history and the main screen in rows of another width. n rows are written, in a ring from row 0 on;
   the cursor and the screen's first row are looked for on the way. If the screen was full, its last row
   stays the last one, and history comes back into sight above; else its first row stays the first. */
static void wrap_anew(const vt *t, vt_page *to, int cols, int rows, vt_cursor *cur, int64_t *total)
{
    const vt_page *p = &t->page[0];
    int last = t->rows - 1, x = 0, n = 0, cx = 0, cy = 0, first = 0;
    while (last > cur->y && !length(cells(p, t->cols, last), t->cols)) last--;
#define ROW(i) (to->cells + (size_t)((i) % to->cap) * (size_t)cols)
#define NEXT(w) (to->wrap[n % to->cap] = (w), n++, x = 0, memset(ROW(n), 0, (size_t)cols * sizeof(vt_cell)), to->wrap[n % to->cap] = 0)
    for (int y = -p->hist; y <= last; y++) {
        const vt_cell *c = cells(p, t->cols, y);
        int len = length(c, t->cols), on = p->wrap[at(p, y)] && y < last, mark = y == cur->y ? cur->x + cur->late : -1;
        if (!on) len = seen(c, t->cols);
        /* a full row's last cell stays empty if a wide character did not fit there */
        else if (len < t->cols - 1 || !(cells(p, t->cols, y + 1)->ch & VT_WIDE)) len = t->cols;
        if (y == 0) first = n;
        for (int i = 0; i < len || i <= mark; i++) {
            if (i == mark) { cx = x; cy = n; }
            if (i >= t->cols || (i >= len && i >= mark) || c[i].ch & VT_TAIL) continue;
            int w = c[i].ch & VT_WIDE ? 2 : 1;
            if (x + w > cols) { NEXT(1); if (i == mark) { cx = x; cy = n; } }
            ROW(n)[x] = c[i];
            if (w == 2) ROW(n)[x + 1] = (vt_cell){ VT_TAIL | (c[i].ch & ~(uint32_t)(VT_CHAR | VT_WIDE)), c[i].fg, c[i].bg };
            x += w;
        }
        if (!on && y < last) NEXT(0);
    }
    int end = n + 1, full = last == t->rows - 1;                        /* how many rows there are now */
    int top = full || end - first > rows ? end - rows : first;
    if (top > cy) top = cy;
    if (top < 0) top = 0;
    while (n + 1 < top + rows) NEXT(0);
    int oldest = n + 1 > to->cap ? n + 1 - to->cap : 0;
    to->first = top % to->cap;
    to->hist = top - oldest;
    *total = top;
    cur->late = cx >= cols;
    cur->x = cur->late ? cols - 1 : cx;
    cur->y = cy - top;
#undef ROW
#undef NEXT
}

int vt_resize(vt *t, int cols, int rows)
{
    cols = clamp(cols, 2, VT_MAX_COLS);
    rows = clamp(rows, 1, VT_MAX_ROWS);
    if (cols == t->cols && rows == t->rows) return 0;
    vt_page main, alt;
    if (new_page(&main, cols, rows + VT_HISTORY)) return -1;
    if (new_page(&alt, cols, rows)) { free(main.cells); free(main.wrap); return -1; }
    /* the main screen's cursor is the one that was saved when the alternate one was opened */
    wrap_anew(t, &main, cols, rows, t->alt ? &t->saved[0] : &t->cur, &t->total);
    for (int y = 0; y < rows && y < t->rows; y++) {
        const vt_cell *c = cells(&t->page[1], t->cols, y);
        int n = cols < t->cols ? cols : t->cols;
        memcpy(cells(&alt, cols, y), c, (size_t)n * sizeof *c);
        if (c[n - 1].ch & VT_WIDE) cells(&alt, cols, y)[n - 1] = (vt_cell){ 0 };
    }
    for (int i = 0; i < 2; i++) { free(t->page[i].cells); free(t->page[i].wrap); }
    t->page[0] = main;
    t->page[1] = alt;
    if (cols > t->cols) tabs(t, t->cols);
    t->cols = cols;
    t->rows = rows;
    t->top = 0;
    t->bottom = rows - 1;
    vt_cursor *all[] = { &t->cur, &t->saved[0], &t->saved[1] };
    for (int i = 0; i < 3; i++) {
        if (all[i]->x >= cols || (all[i]->late && all[i]->x != cols - 1)) all[i]->late = 0;
        all[i]->x = clamp(all[i]->x, 0, cols - 1);
        all[i]->y = clamp(all[i]->y, 0, rows - 1);
    }
    t->changes++;
    return 0;
}

/* ------------------------------------------------------------------ the cursor and characters */

static void go(vt *t, int x, int y)
{
    t->cur.x = clamp(x, 0, t->cols - 1);
    t->cur.y = clamp(y, 0, t->rows - 1);
    t->cur.late = 0;
}
static void go_to(vt *t, int x, int y)                  /* as a program counts, from the region's top in origin mode */
{
    if (t->cur.origin) go(t, x, clamp(y + t->top, t->top, t->bottom));
    else go(t, x, y);
}
static void up_down(vt *t, int by)                      /* not out of the region, if it is in there */
{
    int y = t->cur.y, least = y >= t->top ? t->top : 0, most = y <= t->bottom ? t->bottom : t->rows - 1;
    go(t, t->cur.x, clamp(y + by, least, most));
}
static void line_feed(vt *t)
{
    if (t->cur.y == t->bottom) scroll_up(t, t->top, t->bottom, 1);
    else if (t->cur.y < t->rows - 1) t->cur.y++;
}
static void reverse_feed(vt *t)
{
    if (t->cur.y == t->top) scroll_down(t, t->top, t->bottom, 1);
    else if (t->cur.y) t->cur.y--;
    t->cur.late = 0;
}
static void tab_to(vt *t, int n)                        /* n stops on, or back */
{
    int x = t->cur.x, by = n < 0 ? -1 : 1;
    for (n = abs(n); n > 0 && x + by >= 0 && x + by < t->cols; ) if (t->tab[x += by]) n--;
    go(t, x, t->cur.y);
}

/* DEC's line drawing characters, for ` to ~ */
static const uint16_t lines[] = {
    0x25c6, 0x2592, 0x2409, 0x240c, 0x240d, 0x240a, 0xb0, 0xb1, 0x2424, 0x240b, 0x2518, 0x2510, 0x250c, 0x2514, 0x253c,
    0x23ba, 0x23bb, 0x2500, 0x23bc, 0x23bd, 0x251c, 0x2524, 0x2534, 0x252c, 0x2502, 0x2264, 0x2265, 0x3c0, 0x2260, 0xa3, 0xb7,
};

static void shift(vt *t, int n)                         /* what is at the cursor and after it goes n cells right, or left */
{
    vt_cell *c = vt_row(t, t->cur.y);
    int x = t->cur.x, k = clamp(abs(n), 0, t->cols - x), stay = t->cols - x - k;
    if (x && c[x].ch & VT_TAIL) c[x - 1].ch = c[x].ch = 0;
    if (n < 0 && x + k < t->cols && c[x + k].ch & VT_TAIL) c[x + k].ch = 0;
    if (n > 0) memmove(c + x + k, c + x, (size_t)stay * sizeof *c);
    else memmove(c + x, c + x + k, (size_t)stay * sizeof *c);
    for (int i = n > 0 ? x : x + stay, e = i + k; i < e; i++) c[i] = (vt_cell){ 0, 0, t->cur.pen.bg };
    if (c[t->cols - 1].ch & VT_WIDE) c[t->cols - 1].ch = 0;
    *wrap(t, t->cur.y) = 0;
    t->cur.late = 0;
}

static void character(vt *t, unsigned cp)
{
    if (t->cur.line[t->cur.set] && cp >= '`' && cp <= '~') cp = lines[cp - '`'];
    int w = vt_width(cp);
    if (!w) return;                                     /* an accent to put over the last one: left out */
    if (t->wraps && (t->cur.late || t->cur.x + w > t->cols)) {
        *wrap(t, t->cur.y) = 1;
        line_feed(t);
        t->cur.x = 0;
    }
    if (t->cur.x + w > t->cols) t->cur.x = t->cols - w;
    t->cur.late = 0;
    if (t->insert) shift(t, w);
    vt_cell *c = vt_row(t, t->cur.y) + t->cur.x;
    if (c->ch & VT_TAIL) c[-1].ch = 0;
    if (t->cur.x + w < t->cols && c[w].ch & VT_TAIL) c[w].ch = 0;
    *c = t->cur.pen;
    c->ch |= cp;
    if (w == 2) { c[1] = t->cur.pen; c[1].ch |= VT_TAIL; c->ch |= VT_WIDE; }
    t->last = cp;
    t->cur.x += w;
    if (t->cur.x >= t->cols) { t->cur.x = t->cols - 1; t->cur.late = t->wraps; }
}

static void control(vt *t, int b)
{
    switch (b) {
    case 7: t->bells++; break;
    case 8: go(t, t->cur.x - 1, t->cur.y); break;
    case 9: tab_to(t, 1); break;
    case 10: case 11: case 12: line_feed(t); t->cur.late = 0; if (t->newline) t->cur.x = 0; break;
    case 13: go(t, 0, t->cur.y); break;
    case 14: t->cur.set = 1; break;
    case 15: t->cur.set = 0; break;
    }
}

/* ------------------------------------------------------------------ sequences */

static void answer(vt *t, const char *s) { if (t->send) t->send(t->user, s, strlen(s)); }

static void keep_cursor(vt *t) { t->saved[t->alt] = t->cur; }
static void back_to_cursor(vt *t) { t->cur = t->saved[t->alt]; }

static void show_page(vt *t, int alt)
{
    if (t->alt == alt) return;
    t->alt = alt;
    if (alt) for (int y = 0; y < t->rows; y++) erase(t, y, 0, t->cols);
}

static int mode(vt *t, int m, int set)                  /* set 0 or 1; -1: which it is now, or -1 for one not known */
{
    int *flag = NULL, not = 0;
    switch (m) {
    case 1: flag = &t->app_cursor; break;
    case 5: flag = &t->reverse; break;
    case 6: flag = &t->cur.origin; break;
    case 7: flag = &t->wraps; break;
    case 25: flag = &t->hidden; not = 1; break;
    case 1004: flag = &t->focus; break;
    case 1006: flag = &t->sgr; break;
    case 2004: flag = &t->brackets; break;
    case 1000: case 1002: case 1003:
        if (set >= 0) t->mouse = set ? m : 0;
        return t->mouse == m;
    case 1048:
        if (set > 0) keep_cursor(t);
        else if (!set) back_to_cursor(t);
        return 1;
    case 47: case 1047: case 1049:
        if (set >= 0 && set != t->alt) {
            if (set) {
                keep_cursor(t);
                show_page(t, 1);
            } else {
                show_page(t, 0);
                if (m == 1049) back_to_cursor(t);
            }
        }
        return t->alt;
    default: return -1;
    }
    if (set < 0) return *flag ^ not;
    *flag = set ^ not;
    if (m == 6) go_to(t, 0, 0);
    if (m == 7) t->cur.late = 0;
    return set;
}

/* the color after a 38 or 48 at i, into *to; returns the last parameter that is part of it */
static int color(const vt *t, int i, uint32_t *to)
{
    int parts = 0;                                      /* 38:2::r:g:b and 38:5:n, or with ';' */
    while (i + 1 + parts < t->np && t->sub >> (i + 1 + parts) & 1) parts++;
    int end = parts ? i + parts : t->np - 1;
    const int *p = t->p + i + 1;
    int have = end - i;
    if (have >= 2 && p[0] == 5) {
        if (p[1] >= 0 && p[1] < 256) *to = VT_INDEX | (uint32_t)p[1];
        return parts ? end : i + 2;
    }
    if (have >= 4 && p[0] == 2) {
        const int *c = parts >= 5 ? p + 2 : p + 1;
        *to = VT_RGB | (uint32_t)(clamp(c[0], 0, 255) << 16 | clamp(c[1], 0, 255) << 8 | clamp(c[2], 0, 255));
        return parts ? end : i + 4;
    }
    return parts ? end : t->np;
}

static void looks(vt *t)                                /* SGR */
{
    vt_cell *pen = &t->cur.pen;
    if (!t->np) *pen = (vt_cell){ 0 };
    for (int i = 0; i < t->np; i++) {
        int v = t->p[i] < 0 ? 0 : t->p[i], more = i + 1 < t->np && t->sub >> (i + 1) & 1;
        static const uint32_t bit[] = { 0, VT_BOLD, VT_DIM, VT_ITALIC, VT_UNDER, 0, 0, VT_INVERSE, VT_HIDDEN, VT_STRIKE };
        if (v == 0) *pen = (vt_cell){ 0 };
        else if (v == 4 && more) { if (t->p[i + 1]) pen->ch |= VT_UNDER; else pen->ch &= ~(uint32_t)VT_UNDER; }
        else if (v < 10) pen->ch |= bit[v];
        else if (v == 21) pen->ch |= VT_UNDER;
        else if (v == 22) pen->ch &= ~(uint32_t)(VT_BOLD | VT_DIM);
        else if (v > 22 && v < 30) pen->ch &= ~bit[v - 20];
        else if (v >= 30 && v < 38) pen->fg = VT_INDEX | (uint32_t)(v - 30);
        else if (v == 38) i = color(t, i, &pen->fg);
        else if (v == 39) pen->fg = 0;
        else if (v >= 40 && v < 48) pen->bg = VT_INDEX | (uint32_t)(v - 40);
        else if (v == 48) i = color(t, i, &pen->bg);
        else if (v == 49) pen->bg = 0;
        else if (v == 58) { uint32_t c; i = color(t, i, &c); }          /* an underline's own color */
        else if (v >= 90 && v < 98) pen->fg = VT_INDEX | (uint32_t)(v - 90 + 8);
        else if (v >= 100 && v < 108) pen->bg = VT_INDEX | (uint32_t)(v - 100 + 8);
        while (i + 1 < t->np && t->sub >> (i + 1) & 1) i++;
    }
}

static void csi(vt *t, int f)
{
    int x = t->cur.x, y = t->cur.y;
    int n = t->np && t->p[0] > 0 ? t->p[0] : 1;         /* a count: 1 if it is left out */
    int m = t->np > 1 && t->p[1] > 0 ? t->p[1] : 1;
    int what = t->np && t->p[0] > 0 ? t->p[0] : 0;      /* a choice: 0 if it is left out */
    char s[64];
    if (t->lead == '?') {
        if (t->inter == '$' && f == 'p') {
            int is = mode(t, what, -1);
            snprintf(s, sizeof s, "\033[?%d;%d$y", what, is < 0 ? 0 : 2 - is);
            answer(t, s);
        } else if (!t->inter && (f == 'h' || f == 'l'))
            for (int i = 0; i < t->np; i++) mode(t, t->p[i], f == 'h');
        else if (!t->inter && (f == 'J' || f == 'K')) { t->lead = 0; csi(t, f); }
        return;
    }
    if (t->lead == '>') {
        if (f == 'c') answer(t, "\033[>0;276;0c");
        return;
    }
    if (t->lead) return;
    if (t->inter) {
        if (t->inter == ' ' && f == 'q') t->shape = clamp(what, 0, 6);
        else if (t->inter == '!' && f == 'p') soft_reset(t);
        return;
    }
    switch (f) {
    case '@': shift(t, n); break;
    case 'A': up_down(t, -n); break;
    case 'B': case 'e': up_down(t, n); break;
    case 'C': case 'a': go(t, x + n, y); break;
    case 'D': go(t, x - n, y); break;
    case 'E': up_down(t, n); t->cur.x = 0; break;
    case 'F': up_down(t, -n); t->cur.x = 0; break;
    case 'G': case '`': go(t, n - 1, y); break;
    case 'H': case 'f': go_to(t, m - 1, n - 1); break;
    case 'I': tab_to(t, n); break;
    case 'Z': tab_to(t, -n); break;
    case 'd': go_to(t, x, n - 1); break;
    case 'J':
        if (what == 3) { if (!t->alt) t->page[0].hist = 0; break; }
        if (what == 0) erase(t, y, x, t->cols);
        if (what == 1) erase(t, y, 0, x + 1);
        for (int i = what ? 0 : y + 1; i < (what == 1 ? y : t->rows); i++) erase(t, i, 0, t->cols);
        t->cur.late = 0;
        break;
    case 'K':
        erase(t, y, what ? 0 : x, what == 1 ? x + 1 : t->cols);
        t->cur.late = 0;
        break;
    case 'X': erase(t, y, x, n < t->cols - x ? x + n : t->cols); t->cur.late = 0; break;
    case 'P': shift(t, -clamp(n, 1, t->cols)); break;
    case 'L': case 'M':
        if (y < t->top || y > t->bottom) break;
        if (f == 'L') scroll_down(t, y, t->bottom, n);
        else {                                          /* lines cut out of the text are no history */
            n = clamp(n, 1, t->bottom - y + 1);
            for (int i = y; i <= t->bottom; i++) {
                if (i + n <= t->bottom) copy_row(t, i, i + n);
                else erase(t, i, 0, t->cols);
            }
        }
        go(t, 0, y);
        break;
    case 'S': scroll_up(t, t->top, t->bottom, n); break;
    case 'T': if (t->np <= 1) scroll_down(t, t->top, t->bottom, n); break;
    case 'b': if (t->last) for (n = clamp(n, 1, t->cols * t->rows); n > 0; n--) character(t, t->last); break;
    case 'c': if (!what) answer(t, "\033[?62;22c"); break;       /* a VT220 with colors */
    case 'g':
        if (!what) t->tab[x] = 0;
        if (what == 3) memset(t->tab, 0, sizeof t->tab);
        break;
    case 'h': case 'l':
        for (int i = 0; i < t->np; i++) {
            if (t->p[i] == 4) t->insert = f == 'h';
            if (t->p[i] == 20) t->newline = f == 'h';
        }
        break;
    case 'm': looks(t); break;
    case 'n':
        if (what == 5) answer(t, "\033[0n");
        if (what == 6) {
            snprintf(s, sizeof s, "\033[%d;%dR", y + 1 - (t->cur.origin ? t->top : 0), x + 1);
            answer(t, s);
        }
        break;
    case 'r': {
        int top = n - 1, bottom = t->np > 1 && t->p[1] > 0 ? t->p[1] - 1 : t->rows - 1;
        if (bottom >= t->rows) bottom = t->rows - 1;
        if (top >= bottom) break;
        t->top = top;
        t->bottom = bottom;
        go_to(t, 0, 0);
        break;
    }
    case 's': keep_cursor(t); break;
    case 'u': back_to_cursor(t); break;
    case 't':
        if (what == 18) { snprintf(s, sizeof s, "\033[8;%d;%dt", t->rows, t->cols); answer(t, s); }
        break;
    }
}

static void escape(vt *t, int f)
{
    if (t->inter == '(' || t->inter == ')') { t->cur.line[t->inter == ')'] = f == '0'; return; }
    if (t->inter == '#' && f == '8') {                  /* a screen of E, to test with */
        for (int y = 0; y < t->rows; y++) {
            for (int x = 0; x < t->cols; x++) vt_row(t, y)[x] = (vt_cell){ 'E', 0, 0 };
            *wrap(t, y) = 0;
        }
        go(t, 0, 0);
    }
    if (t->inter) return;
    switch (f) {
    case '7': keep_cursor(t); break;
    case '8': back_to_cursor(t); break;
    case 'D': line_feed(t); t->cur.late = 0; break;
    case 'E': line_feed(t); go(t, 0, t->cur.y); break;
    case 'H': t->tab[t->cur.x] = 1; break;
    case 'M': reverse_feed(t); break;
    case 'Z': answer(t, "\033[?62;22c"); break;
    case 'c': vt_reset(t); break;
    }
}

/* the title, and what the colors are, which an editor asks to see if it is on a dark screen. All else, such
   as reading or setting the clipboard, a program gets no answer to. */
static void osc(vt *t)
{
    t->str[t->nstr] = 0;
    char *s = strchr(t->str, ';');
    if (!s) return;
    *s++ = 0;
    int what = atoi(t->str), n = 0;
    if ((what == 10 || what == 11) && !strcmp(s, "?")) {
        uint32_t c = what == 10 ? t->ink : t->paper;
        char a[48];
        snprintf(a, sizeof a, "\033]%d;rgb:%02x%02x/%02x%02x/%02x%02x\033\\", what, c >> 16 & 255, c >> 16 & 255,
                 c >> 8 & 255, c >> 8 & 255, c & 255, c & 255);
        answer(t, a);
    }
    if (what != 0 && what != 2) return;
    for (; *s && n < (int)sizeof t->title - 1; s++) if ((unsigned char)*s >= 32 && *s != 127) t->title[n++] = *s;
    t->title[n] = 0;
    /* no part of a character at the end, if it was cut there */
    int k = n;
    while (k && (t->title[k - 1] & 0xc0) == 0x80) k--;
    unsigned lead = k ? (unsigned char)t->title[k - 1] : 0;
    if (lead >= 0xc0 && n - k < (lead >= 0xf0 ? 3 : lead >= 0xe0 ? 2 : 1)) t->title[k - 1] = 0;
}

static void byte(vt *t, unsigned b)
{
    if (t->state == OSC || t->state == STRING || t->state == OSC_ESC || t->state == STRING_ESC) {
        int title = t->state == OSC || t->state == OSC_ESC;
        if (t->state == OSC_ESC || t->state == STRING_ESC) {            /* ESC \ ends it; ESC anything starts anew */
            if (title && b == '\\') osc(t);
            t->state = ESCAPE;
            t->inter = 0;
            if (b == '\\') { t->state = GROUND; return; }
        } else {
            if (b == 0x1b) t->state = title ? OSC_ESC : STRING_ESC;
            else if (b == 0x18 || b == 0x1a) t->state = GROUND;
            else if (b == 7 && title) { osc(t); t->state = GROUND; }
            else if (title && t->nstr < (int)sizeof t->str - 1) t->str[t->nstr++] = (char)b;
            return;
        }
    }
    if (b < 32 || b == 127) {
        if (t->need) { t->need = 0; character(t, 0xfffd); }
        if (b == 0x1b) { t->state = ESCAPE; t->inter = 0; }
        else if (b == 0x18 || b == 0x1a) t->state = GROUND;
        else control(t, (int)b);
        return;
    }
    switch (t->state) {
    case GROUND:
        if (t->need) {
            if ((b & 0xc0) == 0x80) {
                t->cp = t->cp << 6 | (b & 63);
                if (--t->need) return;
                if (t->cp < t->least || t->cp > 0x10ffff || (t->cp >= 0xd800 && t->cp < 0xe000)) t->cp = 0xfffd;
                if (t->cp >= 0xa0) character(t, t->cp);                 /* those before it are controls */
                return;
            }
            t->need = 0;
            character(t, 0xfffd);
        }
        if (b < 0x80) { character(t, b); return; }
        t->need = b >= 0xf0 && b < 0xf5 ? 3 : b >= 0xe0 && b < 0xf0 ? 2 : b >= 0xc2 && b < 0xe0 ? 1 : 0;
        if (!t->need) { character(t, 0xfffd); return; }
        t->cp = b & (63u >> t->need);
        t->least = t->need == 3 ? 0x10000 : t->need == 2 ? 0x800 : 0x80;
        return;
    case ESCAPE:
        if (b < 0x30) { t->inter = (int)b; return; }
        t->state = GROUND;
        if (!t->inter && b == '[') { t->state = CSI; t->np = t->lead = 0; t->sub = 0; }
        else if (!t->inter && b == ']') { t->state = OSC; t->nstr = 0; }
        else if (!t->inter && strchr("PX^_", (int)b)) t->state = STRING;
        else if (b < 0x80) escape(t, (int)b);
        return;
    case CSI:
        if (b >= '0' && b <= '9') {
            if (!t->np) t->p[t->np++] = -1;
            int *p = &t->p[t->np - 1];
            if (t->lead != -1) *p = clamp((*p < 0 ? 0 : *p) * 10 + (int)b - '0', 0, 99999);
        } else if (b == ';' || b == ':') {
            if (!t->np) t->p[t->np++] = -1;
            if (t->np == (int)(sizeof t->p / sizeof *t->p)) { t->lead = -1; return; }     /* too many: read over it all */
            if (b == ':') t->sub |= 1u << t->np;
            t->p[t->np++] = -1;
        } else if (b >= 0x3c && b <= 0x3f) t->lead = t->np || t->inter ? -1 : (int)b;
        else if (b < 0x30) t->inter = (int)b;
        else { t->state = GROUND; if (b < 0x7f) csi(t, (int)b); }
        return;
    }
}

void vt_put(vt *t, const void *bytes, size_t n)
{
    const unsigned char *b = bytes;
    for (size_t i = 0; i < n; i++) byte(t, b[i]);
    t->changes++;
}

/* ------------------------------------------------------------------ text out of it */

static int put_utf8(char *d, unsigned cp)
{
    if (cp < 0x80) { *d = (char)cp; return 1; }
    int n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (int i = n - 1; i > 0; i--, cp >>= 6) d[i] = (char)(0x80 | (cp & 63));
    d[0] = (char)((0xf00 >> n & 0xff) | cp);
    return n;
}

char *vt_text(const vt *t, int x0, int y0, int x1, int y1)
{
    int oldest = -t->page[t->alt].hist;
    if (y0 < oldest) { y0 = oldest; x0 = 0; }
    if (y1 >= t->rows) { y1 = t->rows - 1; x1 = t->cols; }
    size_t rows = y1 < y0 ? 0 : (size_t)(y1 - y0 + 1), n = 0;
    char *s = malloc(rows * ((size_t)t->cols * 4 + 1) + 1);
    if (!s) return NULL;
    for (int y = y0; y <= y1; y++) {
        const vt_cell *c = vt_row(t, y);
        int on = vt_wraps(t, y), len = on ? t->cols : vt_length(t, y), end = y == y1 && x1 < len ? x1 : len;
        size_t kept = n;                                /* spaces at a line's end are left out */
        for (int x = y == y0 ? clamp(x0, 0, t->cols) : 0; x < end; x++) {
            if (c[x].ch & VT_TAIL) continue;
            unsigned cp = c[x].ch & VT_CHAR;
            if (!cp && on && x == t->cols - 1) continue;
            n += (size_t)put_utf8(s + n, cp ? cp : ' ');
            if (cp && cp != ' ') kept = n;
        }
        if (!on) n = kept;
        if (!on && y < y1) s[n++] = '\n';
    }
    s[n] = 0;
    return s;
}

static int in_word(const vt *t, int x, int y)
{
    unsigned cp = vt_row(t, y)[x].ch & VT_CHAR;
    if (vt_row(t, y)[x].ch & VT_TAIL) return 1;
    return cp > 32 && !strchr("\"'`()[]{}<>|;,*!", cp < 128 ? (int)cp : 'a');
}
void vt_word(const vt *t, int *x0, int *y0, int *x1, int *y1)
{
    int x = *x0, y = *y0, oldest = -t->page[t->alt].hist, is = in_word(t, x, y);
    while (is) {
        int bx = x - 1, by = y;
        if (bx < 0) { bx = t->cols - 1; by--; }
        if (by < oldest || (by < y && !vt_wraps(t, by)) || !in_word(t, bx, by)) break;
        x = bx;
        y = by;
    }
    int ex = *x0, ey = *y0;
    while (is) {
        int nx = ex + 1, ny = ey;
        if (nx >= t->cols) { nx = 0; ny++; }
        if (ny >= t->rows || (ny > ey && !vt_wraps(t, ey)) || !in_word(t, nx, ny)) break;
        ex = nx;
        ey = ny;
    }
    *x0 = x;
    *y0 = y;
    *x1 = ex + 1;
    *y1 = ey;
}

/* ------------------------------------------------------------------ what keys send */

int vt_char(unsigned cp, int mods, char *s)
{
    int n = 0;
    if (mods & VT_CTRL) {
        if (cp >= 'a' && cp <= 'z') cp -= 96;
        else if (cp >= '@' && cp <= '_') cp -= 64;
        else if (cp == ' ' || cp == '2') cp = 0;
        else if (cp >= '3' && cp <= '7') cp -= '3' - 27;
        else if (cp == '/' || cp == '-') cp = 31;
        else if (cp == '8' || cp == '?') cp = 127;
    }
    if (mods & VT_ALT) s[n++] = 27;
    return n + put_utf8(s + n, cp);
}

int vt_key(const vt *t, int key, int mods, char *s)
{
    static const char letter[] = "ABCDHF";              /* from VT_UP on */
    static const uint8_t number[] = { 2, 3, 5, 6 }, f[] = { 15, 17, 18, 19, 20, 21, 23, 24 };
    int m = mods + 1;
    if (key >= VT_UP && key <= VT_END) {
        char c = letter[key - VT_UP];
        return mods ? snprintf(s, VT_KEY, "\033[1;%d%c", m, c) : snprintf(s, VT_KEY, "\033%c%c", t->app_cursor ? 'O' : '[', c);
    }
    if ((key >= VT_INS && key <= VT_PGDN) || (key >= VT_F1 + 4 && key <= VT_F12)) {
        int k = key <= VT_PGDN ? number[key - VT_INS] : f[key - VT_F1 - 4];
        return mods ? snprintf(s, VT_KEY, "\033[%d;%d~", k, m) : snprintf(s, VT_KEY, "\033[%d~", k);
    }
    if (key >= VT_F1 && key < VT_F1 + 4) {
        char c = (char)('P' + key - VT_F1);
        return mods ? snprintf(s, VT_KEY, "\033[1;%d%c", m, c) : snprintf(s, VT_KEY, "\033O%c", c);
    }
    if (key == VT_TABKEY && mods & VT_SHIFT) return snprintf(s, VT_KEY, "\033[Z");
    int alt = mods & VT_ALT;
    switch (key) {
    case VT_ESC: return vt_char(27, alt, s);
    case VT_TABKEY: return vt_char(9, alt, s);
    case VT_ENTER: return t->newline ? snprintf(s, VT_KEY, "\r\n") : vt_char(13, alt, s);
    case VT_BACK: return vt_char(mods & VT_CTRL ? 8 : 127, alt, s);
    }
    return 0;
}

int vt_mouse(const vt *t, int button, int down, int x, int y, char *s)
{
    if (!t->mouse || (down == 2 && t->mouse == 1000) || (button >= 64 && !down)) return 0;
    int b = button + (down == 2 ? 32 : 0);
    x = clamp(x, 0, t->cols - 1);
    y = clamp(y, 0, t->rows - 1);
    if (t->sgr) return snprintf(s, VT_KEY, "\033[<%d;%d;%d%c", b, x + 1, y + 1, down ? 'M' : 'm');
    if (x > 222 || y > 222) return 0;                   /* the old way has a byte for each */
    memcpy(s, "\033[M", 3);
    s[3] = (char)(32 + (down ? b : 3));
    s[4] = (char)(33 + x);
    s[5] = (char)(33 + y);
    return 6;
}

/* No control character gets through but tabs and ends of lines: an escape sequence in a text copied from
   somewhere could end the brackets, and what follows would run as if typed. */
char *vt_paste(const vt *t, const char *text, size_t *n)
{
    size_t len = strlen(text), k = 0;
    char *s = malloc(len + 13);
    if (!s) return NULL;
    if (t->brackets) { memcpy(s, "\033[200~", 6); k = 6; }
    for (size_t i = 0; i < len; i++) {
        unsigned char b = (unsigned char)text[i];
        if (b == '\r' && text[i + 1] == '\n') continue;
        if (b == 0xc2 && (unsigned char)text[i + 1] < 0xa0 && (unsigned char)text[i + 1] >= 0x80) { i++; continue; }
        if (b == '\n') s[k++] = '\r';
        else if ((b >= 32 && b != 127) || b == '\t' || b == '\r') s[k++] = (char)b;
    }
    if (t->brackets) { memcpy(s + k, "\033[201~", 6); k += 6; }
    s[k] = 0;
    *n = k;
    return s;
}
