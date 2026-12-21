/* paint: finger painting, with any number of fingers at once.
 * Each move event also carries the touch positions since the previous event
 * (AMotionEvent_getHistoricalX/Y); using them keeps fast strokes smooth.
 * The picture is saved after every change (capk_save) and loaded at start (capk_load);
 * the colors come from assets/palette.txt (capk_asset).
 * Top bar: the colors, then brush size, UNDO and CLEAR. */
#include "capk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_COLORS 12
#define MAX_TOUCH 10
#define SAVE_NAME "picture.bin"
#define SAVE_MAGIC 0x544e5043u          /* "CPNT" */
#define SAVE_VERSION 1
#define WHITE RGB(255, 255, 255)

typedef struct { int16_t x, y; } pt;
typedef struct { uint32_t color, width, n, cap; pt *p; } stroke;

static stroke *strokes;                 /* finished strokes, oldest first */
static uint32_t nstrokes, capstrokes;
static struct { int used, id; stroke s; } live[MAX_TOUCH];   /* strokes being drawn */

static uint32_t colors[MAX_COLORS];
static char color_names[MAX_COLORS][40];        /* for a screen reader */
static int ncolors, cur_color;
static const int sizes_dp[] = {3, 8, 20};
static int cur_size = 1;

/* the picture: finished and live strokes over white, at the window's size */
static capk_canvas pic;


/* ------------------------------------------------------------------ strokes */

static void add_pt(stroke *s, float fx, float fy)
{
    int x = fx < -32768 ? -32768 : fx > 32767 ? 32767 : (int)fx;
    int y = fy < -32768 ? -32768 : fy > 32767 ? 32767 : (int)fy;
    if (s->n && s->p[s->n - 1].x == x && s->p[s->n - 1].y == y) return;
    if (s->n == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 64;
        pt *p = realloc(s->p, cap * sizeof *p);
        if (!p) return;
        s->p = p;
        s->cap = cap;
    }
    s->p[s->n].x = (int16_t)x;
    s->p[s->n].y = (int16_t)y;
    s->n++;
    /* draw the new segment (or the first dot) */
    if (pic.px) {
        const pt *b = &s->p[s->n - 1], *a = s->n > 1 ? b - 1 : b;
        capk_line(&pic, a->x, a->y, b->x, b->y, (int)s->width, s->color);
    }
}

static void render(const stroke *s)
{
    for (uint32_t i = 0; i < s->n; i++) {
        const pt *b = &s->p[i], *a = i ? b - 1 : b;
        capk_line(&pic, a->x, a->y, b->x, b->y, (int)s->width, s->color);
    }
}

static void rebuild(void)
{
    if (!pic.px) return;
    capk_clear(&pic, WHITE);
    for (uint32_t i = 0; i < nstrokes; i++) render(&strokes[i]);
    for (int i = 0; i < MAX_TOUCH; i++) if (live[i].used) render(&live[i].s);
}

static void free_strokes(void)
{
    for (uint32_t i = 0; i < nstrokes; i++) free(strokes[i].p);
    nstrokes = 0;
}

/* ------------------------------------------------------------------ save / load */

/* little-endian on every Android ABI; the file is only read back on the same device */
static void save(capk_app *a)
{
    size_t size = 12;
    for (uint32_t i = 0; i < nstrokes; i++) size += 12 + (size_t)strokes[i].n * sizeof(pt);
    uint32_t *buf = malloc(size);
    if (!buf) return;
    uint32_t *w = buf;
    *w++ = SAVE_MAGIC; *w++ = SAVE_VERSION; *w++ = nstrokes;
    for (uint32_t i = 0; i < nstrokes; i++) {
        *w++ = strokes[i].color; *w++ = strokes[i].width; *w++ = strokes[i].n;
        memcpy(w, strokes[i].p, strokes[i].n * sizeof(pt));
        w += strokes[i].n;                 /* sizeof(pt) == sizeof(uint32_t) */
    }
    capk_save(a, SAVE_NAME, buf, size);
    free(buf);
}

static void load(capk_app *a)
{
    size_t size;
    uint32_t *buf = capk_load(a, SAVE_NAME, &size);
    if (!buf) return;
    size_t words = size / 4, o = 3;
    int ok = size % 4 == 0 && words >= 3 && buf[0] == SAVE_MAGIC && buf[1] == SAVE_VERSION
             && buf[2] <= (words - 3) / 3;   /* each stroke takes at least 3 words */
    uint32_t n = ok ? buf[2] : 0;
    stroke *s = n ? calloc(n, sizeof *s) : NULL;
    if (n && !s) ok = 0;
    for (uint32_t i = 0; ok && i < n; i++) {
        if (words - o < 3 || words - o - 3 < buf[o + 2]) { ok = 0; break; }
        s[i].color = buf[o]; s[i].width = buf[o + 1]; s[i].n = s[i].cap = buf[o + 2];
        o += 3;
        s[i].p = malloc(s[i].n * sizeof(pt) + 1);
        if (!s[i].p) { ok = 0; break; }
        memcpy(s[i].p, buf + o, s[i].n * sizeof(pt));
        o += s[i].n;
    }
    if (ok && o == words) {
        strokes = s;
        nstrokes = capstrokes = n;
    } else {
        LOGE("paint: cannot read %s; starting a new picture", SAVE_NAME);
        for (uint32_t i = 0; s && i < n; i++) free(s[i].p);
        free(s);
    }
    free(buf);
}

static void load_palette(capk_app *a)
{
    char *txt = capk_asset(a, "palette.txt", NULL);
    ncolors = 0;
    for (char *line = txt; line && *line && ncolors < MAX_COLORS; ) {
        char *end;
        unsigned long v = strtoul(line, &end, 16);
        if (end - line == 6 && (*end == 0 || strchr(" \t\r\n", *end))) {
            snprintf(color_names[ncolors], sizeof *color_names, "%.*s", (int)strcspn(end, "(\r\n"), *end ? end : "a color");
            colors[ncolors++] = RGB(v >> 16 & 0xff, v >> 8 & 0xff, v & 0xff);
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    free(txt);
    if (!ncolors) {                     /* no asset: black and white */
        LOGE("paint: no colors in assets/palette.txt");
        colors[ncolors++] = RGB(32, 32, 32);
        colors[ncolors++] = WHITE;
    }
}

void app_init(capk_app *a)
{
    /* a second activity in the same process starts from the saved file again */
    free_strokes();
    free(strokes);
    strokes = NULL;
    capstrokes = 0;
    for (int i = 0; i < MAX_TOUCH; i++) { free(live[i].s.p); memset(&live[i], 0, sizeof live[i]); }
    load_palette(a);
    if (cur_color >= ncolors) cur_color = 0;
    load(a);
    rebuild();
    LOGI("paint: %d colors, %u strokes", ncolors, nstrokes);
}

/* ------------------------------------------------------------------ top bar */

enum { HIT_CANVAS, HIT_BAR, HIT_SIZE, HIT_UNDO, HIT_CLEAR, HIT_THEME, HIT_COLOR };  /* + color */

static int row_h(capk_app *a) { return capk_dp(a, 44); }
static int margin(capk_app *a) { return capk_dp(a, 6); }
static int bar_bottom(capk_app *a) { return a->safe_top + 2 * row_h(a) + 3 * margin(a); }

/* the bar: a row of color swatches, and under it the size, undo and clear buttons */
static capk_box bar_row(capk_app *a, int r)
{
    capk_box s = capk_safe(a);
    int m = margin(a);
    capk_box row = { s.x + m, s.y + m + r * (row_h(a) + m), s.w - 2 * m, row_h(a) };
    return row;
}
static capk_box color_box(capk_app *a, int i) { return capk_cell(bar_row(a, 0), i, ncolors, margin(a)); }
/* 0 size, 1 undo, 2 clear, 3 the theme */
static capk_box button_box(capk_app *a, int i) { return capk_cell(bar_row(a, 1), i, 4, margin(a)); }

static int hit(capk_app *a, int x, int y)
{
    if (y >= bar_bottom(a)) return HIT_CANVAS;
    for (int i = 0; i < ncolors; i++) if (capk_inside(color_box(a, i), x, y)) return HIT_COLOR + i;
    for (int i = 0; i < 4; i++) if (capk_inside(button_box(a, i), x, y)) return HIT_SIZE + i;
    return HIT_BAR;
}

static void press(capk_app *a, int what)
{
    if (what >= HIT_COLOR) cur_color = what - HIT_COLOR;
    else if (what == HIT_SIZE)
        cur_size = (cur_size + 1) % (int)(sizeof sizes_dp / sizeof *sizes_dp);
    else if (what == HIT_UNDO && nstrokes) {
        free(strokes[--nstrokes].p);
        rebuild();
        save(a);
    } else if (what == HIT_CLEAR && nstrokes) {
        free_strokes();
        rebuild();
        save(a);
    } else if (what == HIT_THEME) {
        capk_set_theme(a, a->theme + 1);
    }
}

/* the bar's colors, light and dark; the paper stays white */
typedef struct { uint32_t bar, edge, key, ink, off, chosen, swatch; } palette;
static const palette light = {
    RGB(236, 238, 242), RGB(190, 193, 200), RGB(205, 208, 214), RGB(30, 30, 30),
    RGB(150, 150, 155), RGB(20, 20, 20), RGB(160, 163, 170),
};
static const palette dark = {
    RGB(34, 36, 42), RGB(70, 74, 84), RGB(56, 60, 70), RGB(235, 238, 245),
    RGB(120, 124, 134), RGB(240, 240, 240), RGB(90, 94, 104),
};

static void button(capk_canvas *c, const palette *p, capk_box b, int scale, int enabled,
                   const char *label)
{
    capk_button(c, b, scale, p->key, enabled ? p->ink : p->off, label);
}

static void draw_bar(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int line = capk_dp(a, 2);
    capk_rect(c, 0, 0, c->w, bar_bottom(a), p->bar);
    capk_rect(c, 0, bar_bottom(a) - line, c->w, line, p->edge);
    for (int i = 0; i < ncolors; i++) {
        capk_box b = color_box(a, i);
        int edge = i == cur_color ? 2 * line : line / 2 + 1;
        capk_rect(c, b.x, b.y, b.w, b.h, i == cur_color ? p->chosen : p->swatch);
        capk_rect(c, b.x + edge, b.y + edge, b.w - 2 * edge, b.h - 2 * edge, colors[i]);
        capk_access(c, b, CAPK_BUTTON, color_names[i]);
        capk_access_is(i == cur_color ? CAPK_CHOSEN : 0, NULL);
    }
    int scale = capk_dp(a, 3);
    capk_box s = button_box(a, 0);
    button(c, p, s, scale, 1, "");
    capk_access_is(0, (const char *[]){ "Thin lines", "Medium lines", "Thick lines" }[cur_size]);
    int dot = capk_dp(a, sizes_dp[cur_size]) / 2 + 1;    /* outlined: black shows on dark */
    capk_circle(c, s.x + s.w / 2, s.y + s.h / 2, dot + line / 2 + 1, p->ink);
    capk_circle(c, s.x + s.w / 2, s.y + s.h / 2, dot, colors[cur_color]);
    button(c, p, button_box(a, 1), scale, nstrokes > 0, "UNDO");
    button(c, p, button_box(a, 2), scale, nstrokes > 0, "CLEAR");
    capk_theme_button(c, a, button_box(a, 3), scale, p->key, p->ink);
}

/* ------------------------------------------------------------------ draw */

void app_draw(capk_app *a, capk_canvas *c)
{
    if (c->w != pic.w || c->h != pic.h) {     /* first frame, rotation, resize */
        free(pic.px);
        pic.px = malloc((size_t)c->w * c->h * sizeof *pic.px);
        pic.w = pic.px ? c->w : 0;
        pic.h = pic.px ? c->h : 0;
        pic.stride = pic.w;
        if (!pic.px) LOGE("paint: no memory for a %dx%d picture", c->w, c->h);
        rebuild();
    }
    if (pic.px)
        for (int y = 0; y < c->h; y++)
            memcpy(c->px + (size_t)y * c->stride, pic.px + (size_t)y * pic.w, (size_t)c->w * 4);
    else
        capk_clear(c, WHITE);
    draw_bar(a, c);
}

/* ------------------------------------------------------------------ input */

static int find_live(int id)
{
    for (int i = 0; i < MAX_TOUCH; i++) if (live[i].used && live[i].id == id) return i;
    return -1;
}

static void touch_down(capk_app *a, int id, float x, float y)
{
    int what = hit(a, (int)x, (int)y);
    if (what != HIT_CANVAS) { press(a, what); return; }
    for (int i = 0; i < MAX_TOUCH; i++) {
        if (live[i].used) continue;
        live[i].used = 1;
        live[i].id = id;
        live[i].s.color = colors[cur_color];
        live[i].s.width = (uint32_t)capk_dp(a, sizes_dp[cur_size]);
        live[i].s.n = 0;
        add_pt(&live[i].s, x, y);
        return;
    }
}

static void touch_up(capk_app *a, int id, float x, float y)
{
    int i = find_live(id);
    if (i < 0) return;
    add_pt(&live[i].s, x, y);
    live[i].used = 0;
    if (!live[i].s.n) return;
    if (nstrokes == capstrokes) {
        uint32_t cap = capstrokes ? capstrokes * 2 : 64;
        stroke *s = realloc(strokes, cap * sizeof *s);
        if (!s) { rebuild(); return; }      /* no memory: drop the stroke */
        strokes = s;
        capstrokes = cap;
    }
    strokes[nstrokes++] = live[i].s;       /* the stroke now owns the points */
    memset(&live[i].s, 0, sizeof live[i].s);
    save(a);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t action = AMotionEvent_getAction(e);
    size_t idx = (size_t)(action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK)
                 >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    switch (action & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN:
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
        touch_down(a, AMotionEvent_getPointerId(e, idx), AMotionEvent_getX(e, idx),
                   AMotionEvent_getY(e, idx));
        break;
    case AMOTION_EVENT_ACTION_MOVE: {
        size_t np = AMotionEvent_getPointerCount(e), nh = AMotionEvent_getHistorySize(e);
        for (size_t p = 0; p < np; p++) {
            int i = find_live(AMotionEvent_getPointerId(e, p));
            if (i < 0) continue;
            for (size_t h = 0; h < nh; h++)
                add_pt(&live[i].s, AMotionEvent_getHistoricalX(e, p, h),
                       AMotionEvent_getHistoricalY(e, p, h));
            add_pt(&live[i].s, AMotionEvent_getX(e, p), AMotionEvent_getY(e, p));
        }
        break;
    }
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP:
        touch_up(a, AMotionEvent_getPointerId(e, idx), AMotionEvent_getX(e, idx),
                 AMotionEvent_getY(e, idx));
        break;
    case AMOTION_EVENT_ACTION_CANCEL:      /* the gesture went elsewhere: drop live strokes */
        for (int i = 0; i < MAX_TOUCH; i++) live[i].used = 0;
        rebuild();
        break;
    default:
        return 0;
    }
    capk_redraw(a);
    return 1;
}
