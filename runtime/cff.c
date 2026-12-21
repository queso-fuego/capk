/* PostScript outlines (CFF, and CFF2 of variable fonts), which the system's Chinese, Japanese and
 * Korean fonts have in place of TrueType's. Each glyph is a small program that moves a pen: it runs
 * here, its lines and cubic curves going into the same outline as TrueType's do. Hints are skipped,
 * and a variable font draws its default instance. A font is data from outside: every read is
 * bounds-checked, and a program that goes on for too long is stopped. */
#include "font.h"
#include <math.h>
#include <string.h>

#define MAX_STACK 513                   /* CFF2's; CFF needs 48 */
#define MAX_CALLS 10                    /* subroutines inside subroutines */
#define MAX_STEPS 100000                /* operators and numbers in one glyph */

/* ------------------------------------------------------------------ tables */

/* an INDEX: items of any length, one after another */
typedef struct { uint32_t count, size; uint64_t offsets, data, end; } list;

static uint32_t number(const capk_font *f, uint64_t at, uint32_t size)
{
    uint32_t v = 0;
    while (size--) v = v << 8 | u8(f, at++);
    return v;
}

static int read_list(const capk_font *f, uint64_t at, list *l)
{
    uint32_t head = f->cff.two ? 4 : 2;
    l->count = head == 4 ? u32(f, at) : u16(f, at);
    l->end = at + head;
    if (!l->count) return at + head <= f->n;
    l->size = u8(f, at + head);
    l->offsets = at + head + 1;
    l->data = l->offsets + ((uint64_t)l->count + 1) * l->size - 1;      /* offsets count from 1 */
    if (l->size < 1 || l->size > 4 || l->data >= f->n) return 0;
    l->end = l->data + number(f, l->offsets + (uint64_t)l->count * l->size, l->size);
    return l->end <= f->n;
}

typedef struct { uint64_t at, end; } span;

static span item(const capk_font *f, const list *l, uint32_t i)
{
    span s = { 0, 0 };
    if (i >= l->count) return s;
    uint64_t a = l->data + number(f, l->offsets + (uint64_t)i * l->size, l->size);
    uint64_t b = l->data + number(f, l->offsets + ((uint64_t)i + 1) * l->size, l->size);
    if (a < b && b <= l->end) { s.at = a; s.end = b; }
    return s;
}

/* the last two numbers before operator op (12 x is 1200 + x) in a DICT: 0 if it is not there */
static int look_up(const capk_font *f, span d, int op, int64_t v[2])
{
    int64_t last[2] = { 0, 0 };
    while (d.at < d.end) {
        int b = (int)u8(f, d.at++);
        int64_t n;
        if (b == 28) { n = s16(f, d.at); d.at += 2; }
        else if (b == 29) { n = (int32_t)u32(f, d.at); d.at += 4; }
        else if (b == 30) {                             /* a fraction: none that matters here */
            while (d.at < d.end) { uint32_t two = u8(f, d.at++); if ((two & 15) == 15 || two >> 4 == 15) break; }
            n = 0;
        } else if (b >= 32 && b <= 246) n = b - 139;
        else if (b >= 247 && b <= 250) n = (b - 247) * 256 + (int)u8(f, d.at++) + 108;
        else if (b >= 251 && b <= 254) n = -(b - 251) * 256 - (int)u8(f, d.at++) - 108;
        else {
            if (b == 12) b = 1200 + (int)u8(f, d.at++);
            if (b == op) { v[0] = last[0]; v[1] = last[1]; return 1; }
            last[0] = last[1] = 0;
            continue;
        }
        last[0] = last[1];
        last[1] = n;
    }
    return 0;
}

/* an offset in the table, as a place in the file: 0 if it is not there */
static uint64_t offset(const capk_font *f, span d, int op)
{
    int64_t v[2];
    return look_up(f, d, op, v) && v[1] > 0 && v[1] < f->cff.n ? f->cff.at + (uint64_t)v[1] : 0;
}

int capk__cff_open(capk_font *f, uint32_t at, uint32_t n, int two)
{
    list names, tops, strings;
    span top;
    uint64_t next = at + u8(f, (uint64_t)at + 2);
    f->cff.at = at;
    f->cff.n = n;
    f->cff.two = two;
    if (two) {
        top = (span){ next, next + u16(f, (uint64_t)at + 3) };
        next = top.end;
    } else {
        if (!read_list(f, next, &names) || !read_list(f, names.end, &tops) || !read_list(f, tops.end, &strings)) return 0;
        top = item(f, &tops, 0);
        next = strings.end;
    }
    if (top.at >= top.end || top.end > f->n) return 0;
    f->cff.subrs = next;
    f->cff.chars = offset(f, top, 17);
    f->cff.fonts = offset(f, top, 1236);
    f->cff.select = offset(f, top, 1237);
    f->cff.vary = offset(f, top, 24);
    f->cff.top = top.at;
    f->cff.top_end = top.end;
    list l;
    return f->cff.chars && read_list(f, f->cff.chars, &l) && l.count > 0 && read_list(f, next, &l);
}

/* which of the font's parts glyph g is of, for its subroutines */
static uint32_t part_of(const capk_font *f, int g)
{
    uint64_t s = f->cff.select;
    if (!s) return 0;
    int form = (int)u8(f, s);
    if (form == 0) return u8(f, s + 1 + (uint64_t)g);
    if (form != 3 && form != 4) return 0;
    uint32_t wide = form == 4 ? 4 : 2, each = form == 4 ? 6 : 3;        /* first glyph, part */
    uint32_t lo = 0, hi = number(f, s + 1, wide);
    uint64_t r = s + 1 + wide;
    while (hi - lo > 1 && lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (number(f, r + (uint64_t)mid * each, wide) <= (uint32_t)g) lo = mid;
        else hi = mid;
    }
    return number(f, r + (uint64_t)lo * each + wide, each - wide);
}

/* ------------------------------------------------------------------ a glyph's program */

typedef struct {
    const capk_font *f;
    const xform *m;
    outline *o;
    list global, local;
    float stack[MAX_STACK];
    int n;                              /* on the stack */
    int hints, steps, done, open;
    int store;                          /* CFF2: which regions blend is about */
    float x, y, x0, y0;                 /* the pen, and where the contour began */
} program;

static void place(const program *p, float x, float y, float *px, float *py)
{
    const xform *m = p->m;
    *px = (m->a * x + m->c * y + m->e) * p->o->px_per_unit;
    *py = -(m->b * x + m->d * y + m->f) * p->o->px_per_unit;
}

static void line_to(program *p, float dx, float dy)
{
    float ax, ay, bx, by;
    place(p, p->x, p->y, &ax, &ay);
    p->x += dx;
    p->y += dy;
    place(p, p->x, p->y, &bx, &by);
    capk__font_line(p->o, ax, ay, bx, by);
}

static void close_path(program *p)     /* the pen stays where it is: the next contour starts from there */
{
    float x = p->x, y = p->y;
    if (p->open) line_to(p, p->x0 - x, p->y0 - y);
    p->x = x;
    p->y = y;
    p->open = 0;
}

static void move_to(program *p, float dx, float dy)
{
    close_path(p);
    p->x0 = p->x += dx;
    p->y0 = p->y += dy;
    p->open = 1;
}

/* a cubic Bézier as lines, few enough that each stays within 1/10 pixel of the curve */
static void curve_to(program *p, float d1x, float d1y, float d2x, float d2y, float d3x, float d3y)
{
    float x[4] = { p->x }, y[4] = { p->y }, px[4], py[4];
    x[1] = x[0] + d1x; y[1] = y[0] + d1y;
    x[2] = x[1] + d2x; y[2] = y[1] + d2y;
    x[3] = p->x = x[2] + d3x; y[3] = p->y = y[2] + d3y;
    for (int i = 0; i < 4; i++) place(p, x[i], y[i], &px[i], &py[i]);
    float a = hypotf(px[0] - 2 * px[1] + px[2], py[0] - 2 * py[1] + py[2]);
    float b = hypotf(px[1] - 2 * px[2] + px[3], py[1] - 2 * py[2] + py[3]);
    float parts = 1 + sqrtf(7.5f * (a > b ? a : b)), lx = px[0], ly = py[0];
    int n = parts < 32 ? (int)parts : 32;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t, k0 = u * u * u, k1 = 3 * u * u * t, k2 = 3 * u * t * t, k3 = t * t * t;
        float qx = k0 * px[0] + k1 * px[1] + k2 * px[2] + k3 * px[3];
        float qy = k0 * py[0] + k1 * py[1] + k2 * py[2] + k3 * py[3];
        capk__font_line(p->o, lx, ly, qx, qy);
        lx = qx;
        ly = qy;
    }
}

/* hvcurveto and vhcurveto: curves that leave level and arrive upright, and the other way round, in
   turn; the last may arrive at a slant */
static void turning(program *p, int level)
{
    const float *s = p->stack;
    for (int i = 0; i + 4 <= p->n; i += 4, level = !level) {
        float last = p->n - i == 5 ? s[i + 4] : 0;
        if (level) curve_to(p, s[i], 0, s[i + 1], s[i + 2], last, s[i + 3]);
        else curve_to(p, 0, s[i], s[i + 1], s[i + 2], s[i + 3], last);
    }
}

/* hhcurveto and vvcurveto: curves that leave and arrive the same way; the first may leave at a slant */
static void straight(program *p, int level)
{
    const float *s = p->stack;
    int i = p->n & 1;
    float slant = i ? s[0] : 0;
    for (; i + 4 <= p->n; i += 4, slant = 0) {
        if (level) curve_to(p, s[i], slant, s[i + 1], s[i + 2], s[i + 3], 0);
        else curve_to(p, slant, s[i], s[i + 1], s[i + 2], 0, s[i + 3]);
    }
}

static void flex(program *p, int kind)                  /* two curves that are nearly a line */
{
    const float *s = p->stack;
    if (kind == 34 && p->n >= 7) {
        curve_to(p, s[0], 0, s[1], s[2], s[3], 0);
        curve_to(p, s[4], 0, s[5], -s[2], s[6], 0);
    } else if (kind == 35 && p->n >= 12) {
        curve_to(p, s[0], s[1], s[2], s[3], s[4], s[5]);
        curve_to(p, s[6], s[7], s[8], s[9], s[10], s[11]);
    } else if (kind == 36 && p->n >= 9) {
        curve_to(p, s[0], s[1], s[2], s[3], s[4], 0);
        curve_to(p, s[5], 0, s[6], s[7], s[8], -(s[1] + s[3] + s[7]));
    } else if (kind == 37 && p->n >= 11) {
        float dx = s[0] + s[2] + s[4] + s[6] + s[8], dy = s[1] + s[3] + s[5] + s[7] + s[9];
        int level = fabsf(dx) > fabsf(dy);
        curve_to(p, s[0], s[1], s[2], s[3], s[4], s[5]);
        curve_to(p, s[6], s[7], s[8], s[9], level ? s[10] : -dx, level ? -dy : s[10]);
    }
}

/* CFF2: n numbers and, for each, how it changes in every region of the design space. In the default
   instance nothing changes: the n stay. */
static void blend(program *p)
{
    const capk_font *f = p->f;
    uint64_t store = f->cff.vary ? f->cff.vary + 2 : 0;
    int n = p->n > 0 ? (int)p->stack[--p->n] : 0;
    if (!store || p->store < 0 || p->store >= (int)u16(f, store + 6)) { p->done = 1; return; }
    int regions = (int)u16(f, store + u32(f, store + 8 + 4 * (uint64_t)p->store) + 4);
    if (n < 0 || n > p->n || (int64_t)n * (regions + 1) > p->n) { p->done = 1; return; }
    p->n -= n * regions;
}

static void run(program *p, span code, int depth);

static void call(program *p, const list *l, int depth)
{
    int bias = l->count < 1240 ? 107 : l->count < 33900 ? 1131 : 32768;
    float i = p->n > 0 ? p->stack[--p->n] + (float)bias : -1;
    if (i >= 0 && i < (float)l->count && depth < MAX_CALLS) run(p, item(p->f, l, (uint32_t)i), depth + 1);
}

static void run(program *p, span code, int depth)
{
    const capk_font *f = p->f;
    float *s = p->stack;
    while (code.at < code.end && !p->done) {
        int b = (int)u8(f, code.at++), numeral = 1;
        float v = 0;
        if (++p->steps > MAX_STEPS) { p->done = 1; return; }
        if (b == 28) { v = (float)s16(f, code.at); code.at += 2; }
        else if (b == 255) { v = (float)(int32_t)u32(f, code.at) / 65536; code.at += 4; }
        else if (b >= 251) v = (float)(-(b - 251) * 256 - (int)u8(f, code.at++) - 108);
        else if (b >= 247) v = (float)((b - 247) * 256 + (int)u8(f, code.at++) + 108);
        else if (b >= 32) v = (float)(b - 139);
        else numeral = 0;
        if (numeral) {
            if (p->n < MAX_STACK) s[p->n++] = v;
            continue;
        }
        int n = p->n, i = 0;
        switch (b) {
        case 10: call(p, &p->local, depth); continue;       /* these leave the stack to what comes next */
        case 29: call(p, &p->global, depth); continue;
        case 11: return;
        case 15: p->store = n > 0 ? (int)s[n - 1] : 0; break;
        case 16: blend(p); continue;
        case 14: p->done = 1; break;
        case 1: case 3: case 18: case 23: p->hints += n / 2; break;
        case 19: case 20:                                   /* a bit for each hint so far */
            p->hints += n / 2;
            code.at += (uint64_t)(p->hints + 7) / 8;
            break;
        case 21: if (n >= 2) move_to(p, s[n - 2], s[n - 1]); break;     /* before them may be the width */
        case 22: if (n >= 1) move_to(p, s[n - 1], 0); break;
        case 4: if (n >= 1) move_to(p, 0, s[n - 1]); break;
        case 5: for (; i + 2 <= n; i += 2) line_to(p, s[i], s[i + 1]); break;
        case 6: case 7:
            for (int level = b == 6; i < n; i++, level = !level) line_to(p, level ? s[i] : 0, level ? 0 : s[i]);
            break;
        case 8: case 24:
            for (; i + 6 <= n; i += 6) curve_to(p, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
            if (b == 24 && i + 2 <= n) line_to(p, s[i], s[i + 1]);
            break;
        case 25:
            for (; i + 8 <= n; i += 2) line_to(p, s[i], s[i + 1]);
            if (i + 6 <= n) curve_to(p, s[i], s[i + 1], s[i + 2], s[i + 3], s[i + 4], s[i + 5]);
            break;
        case 26: straight(p, 0); break;
        case 27: straight(p, 1); break;
        case 30: turning(p, 0); break;
        case 31: turning(p, 1); break;
        case 12: flex(p, (int)u8(f, code.at++)); break;
        }
        p->n = 0;
    }
}

void capk__cff_outline(const capk_font *f, int g, const xform *m, outline *o)
{
    program p;
    list chars, fonts;
    int64_t v[2];
    memset(&p, 0, sizeof p);
    p.f = f;
    p.m = m;
    p.o = o;
    if (!read_list(f, f->cff.chars, &chars) || !read_list(f, f->cff.subrs, &p.global)) return;
    span part = { f->cff.top, f->cff.top_end };         /* the font, or the part of it that has the glyph */
    if (f->cff.fonts && read_list(f, f->cff.fonts, &fonts)) part = item(f, &fonts, part_of(f, g));
    if (look_up(f, part, 18, v) && v[0] > 0 && v[1] > 0 && v[0] < f->cff.n && v[1] <= f->cff.n - v[0]) {
        span own = { f->cff.at + (uint64_t)v[1], f->cff.at + (uint64_t)v[1] + (uint64_t)v[0] };
        uint64_t at = own.at;
        if (look_up(f, own, 22, v)) p.store = (int)v[1];
        if (look_up(f, own, 19, v) && v[1] > 0 && v[1] < f->cff.n && !read_list(f, at + (uint64_t)v[1], &p.local)) p.local.count = 0;
    }
    run(&p, item(f, &chars, (uint32_t)g), 0);
    close_path(&p);
}
