/* capk UI helpers: boxes for layout and hit-testing, buttons, wrapped text. Immediate mode:
 * an app works out its boxes from the screen size each time it draws and again when it
 * handles a touch, so nothing here keeps state. */
#include "capk.h"
#include <stdio.h>

int capk_dp(const capk_app *a, float dp)
{
    int px = (int)(dp * (float)a->dpi / 160.0f + 0.5f);
    return px < 1 && dp > 0 ? 1 : px;
}

int capk_inside(capk_box b, float x, float y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

capk_box capk_cell(capk_box row, int i, int n, int gap)
{
    /* edges at i * (w + gap) / n: the cells and gaps fill the row exactly */
    long span = (long)row.w + gap;
    int x0 = row.x + (int)(i * span / n), x1 = row.x + (int)((i + 1) * span / n) - gap;
    capk_box b = { x0, row.y, x1 - x0, row.h };
    return b;
}

capk_box capk_safe(const capk_app *a)
{
    capk_box b = { a->safe_left, a->safe_top, a->width - a->safe_left - a->safe_right,
                   a->height - a->safe_top - a->safe_bottom };
    return b;
}

int capk_bottom(const capk_app *a)
{
    int up = a->keyboard_up ? a->keyboard_height : 0;
    return a->height - (up > a->safe_bottom ? up : a->safe_bottom);
}

capk_box capk_inset(capk_box b, int d)
{
    capk_box r = { b.x + d, b.y + d, b.w - 2 * d, b.h - 2 * d };
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

capk_box capk_cross(capk_box a, capk_box b)
{
    int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w, y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    capk_box r = { x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
    return r;
}

void capk_text_right(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s)
{
    capk_text(c, b.x + b.w - capk_text_width(scale, s), b.y, scale, color, s);
}

capk_box capk_fit(capk_box b, int w, int h, int fill)
{
    if (w < 1 || h < 1) return b;
    int high = (int64_t)b.w * h > (int64_t)b.h * w;     /* at b's width it is higher than b */
    int W = high != fill ? (int)((int64_t)b.h * w / h) : b.w, H = high != fill ? b.h : (int)((int64_t)b.w * h / w);
    return (capk_box){ b.x + (b.w - W) / 2, b.y + (b.h - H) / 2, W, H };
}

int capk_text_fit(int max, int min, int w, const char *s)
{
    int scale = max;
    while (scale > min && capk_text_width(scale, s) > w) scale--;
    return scale;
}

void capk_text_center(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s)
{
    capk_text(c, b.x + (b.w - capk_text_width(scale, s)) / 2, b.y + (b.h - 7 * scale) / 2, scale,
              color, s);
}

/* the buttons the last frame drew, for the device tests (capk.c's test mode lists them) */
#define MAX_DRAWN 64
static struct { capk_box b; char label[32]; } drawn[MAX_DRAWN];
static int ndrawn;
void capk__ui_frame(void) { ndrawn = 0; }
int capk__ui_drawn(int i, capk_box *b, const char **label)
{
    if (i < 0 || i >= ndrawn) return 0;
    *b = drawn[i].b;
    *label = drawn[i].label;
    return 1;
}

void capk__ui_note(capk_box b, const char *label)
{
    if (ndrawn == MAX_DRAWN) return;
    drawn[ndrawn].b = b;
    snprintf(drawn[ndrawn].label, sizeof drawn[ndrawn].label, "%s", label);
    ndrawn++;
}

void capk_access(capk_canvas *c, capk_box b, int kind, const char *label)
{
    if (capk__access) capk__access->node(c, b, kind, label);
}
void capk_access_slider(capk_canvas *c, capk_box b, const char *label, float at, const char *value)
{
    if (capk__access) capk__access->slider(c, b, label, at, value);
}
void capk_access_list(capk_canvas *c, capk_box view, float at, float most)
{
    if (capk__access && most > 0) capk__access->list(c, view, at, most);
}
void capk_access_is(int what, const char *say)
{
    if (capk__access) capk__access->is(what, say);
}

void capk_button(capk_canvas *c, capk_box b, int scale, uint32_t bg, uint32_t fg, const char *label)
{
    capk__ui_note(b, label);
    capk_rect(c, b.x, b.y, b.w, b.h, bg);
    int w = capk_text_width(scale, label);
    capk__text(c, b.x + (b.w - w) / 2, b.y + (b.h - 7 * scale) / 2, scale, fg, label);
    capk_access(c, b, CAPK_BUTTON | CAPK__MORE, label);
}

void capk_button_fit(capk_canvas *c, const capk_app *a, capk_box b, int scale, uint32_t bg, uint32_t fg, const char *label)
{
    capk_button(c, b, capk_text_fit(scale, 1, b.w - capk_dp(a, 6), label), bg, fg, label);
}

const char *capk_theme_name(const capk_app *a)
{
    static const char *const names[] = { "AUTO", "LIGHT", "DARK" };
    return names[a->theme >= CAPK_AUTO && a->theme <= CAPK_DARK ? a->theme : CAPK_AUTO];
}

capk_box capk_theme_box(const capk_app *a, int scale, int h, int right, int inset)
{
    capk_box s = capk_safe(a);
    int w = CAPK_THEME_W * scale;
    capk_box b = { s.x + s.w - w - right, s.y + inset, w, h - 2 * inset };
    return b;
}

void capk_theme_button(capk_canvas *c, const capk_app *a, capk_box b, int scale, uint32_t bg,
                       uint32_t fg)
{
    const char *name = capk_theme_name(a);
    static const char *const say[] = { "Colors: the phone's", "Colors: light", "Colors: dark" };
    capk_button(c, b, scale, bg, bg, name);           /* the label is drawn below */
    capk_access_is(0, say[a->theme % 3]);
    /* the circle, a gap and the name, with room around them: smaller if the box is narrow */
    while (scale > 1 && 7 * scale + 3 * scale + capk_text_width(scale, name) + 2 * scale > b.w)
        scale--;
    int r = 7 * scale / 2, ring = scale * 2 / 3 > 1 ? scale * 2 / 3 : 1;
    int w = 2 * r + 3 * scale + capk_text_width(scale, name);
    int cx = b.x + (b.w - w) / 2 + r, cy = b.y + b.h / 2;
    capk_circle(c, cx, cy, r, fg);                    /* a ring, its left half filled */
    capk_circle(c, cx, cy, r - ring, bg);
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r) dx++;
        capk_rect(c, cx - dx, cy + dy, dx, 1, fg);
    }
    capk_text(c, cx + r + 3 * scale, cy - 7 * scale / 2, scale, fg, name);
}

/* one character (the bytes from s to e) at x, y */
static void draw_char(capk_canvas *c, int x, int y, int scale, uint32_t color, const char *s,
                      const char *e)
{
    char one[5] = { 0 };
    for (int i = 0; i < 4 && s + i < e; i++) one[i] = s[i];
    capk__text(c, x, y, scale, color, one);
}

const char *capk_text_wrap(capk_canvas *c, capk_box b, int scale, uint32_t color, const char *s,
                           int *cx, int *cy)
{
    int cw = 6 * scale, lh = CAPK_LINE * scale, right = b.x + b.w, bottom = b.y + b.h;
    int x = b.x, y = b.y;
    const char *all = s;
#define FITS_LINE (y + 7 * scale <= bottom)
#define NEWLINE (x = b.x, y += lh)
    while (*s && FITS_LINE) {
        if (*s == '\n') { s++; NEWLINE; continue; }
        if (*s == ' ') {                     /* a space at the end of a line is dropped */
            s++;
            if (x + cw <= right) x += cw;
            else NEWLINE;
            continue;
        }
        /* a word: up to the next space or newline */
        int n = 0;
        const char *e = s;
        while (*e && *e != ' ' && *e != '\n') { capk_utf8_next(&e); n++; }
        if (x > b.x && x + n * cw - scale > right) { NEWLINE; continue; }   /* wrap before it */
        while (s < e && FITS_LINE) {         /* a word wider than the box breaks anywhere */
            if (x > b.x && x + cw - scale > right) { NEWLINE; continue; }
            const char *q = s;
            capk_utf8_next(&q);
            if (c) draw_char(c, x, y, scale, color, s, q);
            x += cw;
            s = q;
        }
    }
#undef FITS_LINE
#undef NEWLINE
    if (capk__access && c)
        capk__access->text(c, (capk_box){ b.x, b.y, b.w, y + (x > b.x ? lh : 0) - b.y }, all, (size_t)(s - all));
    if (cx) *cx = x;
    if (cy) *cy = y;
    return s;
}
