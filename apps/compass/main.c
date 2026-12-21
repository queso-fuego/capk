/* compass: where north is, what is level, and how heavy the air is, each from the sensors that know
 * (capk_sensor_start), several at once.
 *   COMPASS  the rotation vector, which Android makes of the magnetometer, the accelerometer and the
 *            gyroscope, turns the dial; the magnetometer itself tells when a magnet or iron is near
 *   LEVEL    the accelerometer: a bubble while the phone lies, a liquid in a glass while it stands
 *   AIR      the barometer: the pressure, the height it stands for, and the last five minutes of it.
 *            The tab is there only if the phone has one
 * One button marks the bearing, the attitude or the pressure as it is now, and what follows is told
 * from there. The sums are in sense.c, the drawing of smooth shapes in shapes.c. */
#include "sense.h"
#include "shapes.h"
#include <android/window.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { COMPASS, LEVEL, AIR, TABS };
static const char *const tab_names[TABS] = { "COMPASS", "LEVEL", "AIR" };

#define PAST 300                        /* seconds in the graph, with one reading for each */
static struct {                         /* survives a restart: see capk_keep */
    int tab;
    int marked[TABS];
    float bearing;                      /* the marks */
    level_zero zero;
    float pressure;
    struct { int32_t t; float p; } past[PAST];   /* t: seconds since the phone started; 0: none */
    int next;
} kept;

#define SEA_FILE "sealevel"
static int32_t sea = 1013;              /* the pressure at sea level, hPa */

static int has[TABS];                   /* is there a sensor for it */
static int heard[TABS];                 /* did it say something since the tab was opened */
static smooth east, north, field, up_x, up_y, up_z, air;
static int field_status;
static float heading_error;             /* degrees; 0 or less: not known */
static int lying;
static int turned;                      /* capk_rotation, asked for now and then */

static capk_font *sans, *bold;

/* ------------------------------------------------------------------ the sensors */

static float now_heading(void)
{
    float b = atan2f(east.value, north.value) * 57.29578f;
    return b < 0 ? b + 360 : b;
}
static vec now_up(void) { return (vec){ up_x.value, up_y.value, up_z.value }; }
static level now_level(void) { return level_of(now_up(), kept.zero, turned, lying); }

static void ask_turned(capk_app *a, int64_t t)
{
    static int64_t asked;
    static int w, h;
    if (t - asked < 250000000 && t >= asked && w == a->width && h == a->height) return;
    asked = t; w = a->width; h = a->height;
    int d = capk_rotation(a);
    turned = d < 0 ? 0 : d;
}

/* draw again if what the tab shows, as one number, is now more than `least` from what it was */
static void show(capk_app *a, int tab, float value, float least)
{
    static float shown[TABS];
    if (kept.tab != tab) return;
    if (heard[tab] && fabsf(value - shown[tab]) < least) return;
    if (!heard[tab]) {
        if (tab == COMPASS) LOGI("compass: heading %.0f, error %.0f", (double)value, (double)heading_error);
        else if (tab == LEVEL) LOGI("compass: level %.1f off, %s", (double)now_level().off, lying ? "lying" : "standing");
        else LOGI("compass: pressure %.1f hPa", (double)value);
    }
    heard[tab] = 1;
    shown[tab] = value;
    capk_redraw(a);
}

static void on_rotation(capk_app *a, const ASensorEvent *e)
{
    ask_turned(a, e->timestamp);
    float b = heading(e->u.data, turned) / 57.29578f;
    follow(&east, sinf(b), e->timestamp, 0.08f);
    follow(&north, cosf(b), e->timestamp, 0.08f);
    heading_error = e->type == ASENSOR_TYPE_ROTATION_VECTOR ? e->u.data[4] * 57.29578f : 0;
    show(a, COMPASS, now_heading(), 0.1f);
}

static void on_field(capk_app *a, const ASensorEvent *e)
{
    const ASensorVector *v = &e->u.vector;
    int first = !field.t, was = (int)field.value;
    follow(&field, sqrtf(v->x * v->x + v->y * v->y + v->z * v->z), e->timestamp, 0.5f);
    if (first) LOGI("compass: field %.0f uT", (double)field.value);
    if (was != (int)field.value || field_status != v->status) capk_redraw(a);
    field_status = v->status;
}

static void on_accel(capk_app *a, const ASensorEvent *e)
{
    const ASensorVector *v = &e->u.vector;
    ask_turned(a, e->timestamp);
    follow(&up_x, v->x, e->timestamp, 0.2f);
    follow(&up_y, v->y, e->timestamp, 0.2f);
    follow(&up_z, v->z, e->timestamp, 0.2f);
    level l = now_level();
    lying = l.flat;
    /* changes with either of the two, and from lying to standing */
    show(a, LEVEL, l.flat ? l.right + 3 * l.top + 1000 : l.roll, 0.02f);
}

static void on_air(capk_app *a, const ASensorEvent *e)
{
    float p = follow(&air, e->u.data[0], e->timestamp, 1);
    int32_t t = (int32_t)(e->timestamp / 1000000000);
    int last = (kept.next + PAST - 1) % PAST;
    if (kept.past[last].t != t) {
        kept.past[kept.next].t = t;
        kept.past[kept.next].p = p;
        kept.next = (kept.next + 1) % PAST;
        if (kept.tab == AIR) capk_redraw(a);        /* the graph moves */
    }
    show(a, AIR, p, 0.02f);
}

/* the tab's sensors on, and the other's off; the barometer is always on, for the graph */
static void open_tab(capk_app *a, int tab)
{
    kept.tab = tab;
    heard[tab] = 0;
    if (tab == COMPASS) {
        has[COMPASS] = !capk_sensor_start(a, ASENSOR_TYPE_ROTATION_VECTOR, 20000, on_rotation) ||
                       !capk_sensor_start(a, ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR, 20000, on_rotation);
        capk_sensor_start(a, ASENSOR_TYPE_MAGNETIC_FIELD, 100000, on_field);
    } else {
        capk_sensor_stop(a, ASENSOR_TYPE_ROTATION_VECTOR);
        capk_sensor_stop(a, ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR);
        capk_sensor_stop(a, ASENSOR_TYPE_MAGNETIC_FIELD);
    }
    if (tab == LEVEL) has[LEVEL] = !capk_sensor_start(a, ASENSOR_TYPE_ACCELEROMETER, 20000, on_accel);
    else capk_sensor_stop(a, ASENSOR_TYPE_ACCELEROMETER);
    LOGI("compass: tab %s%s", tab_names[tab], has[tab] ? "" : ", no sensor");
    capk_redraw(a);
}

void app_init(capk_app *a)
{
    if (!sans) sans = capk_font_system("sans-serif");
    if (!bold) bold = capk_font_system_style("sans-serif", 1, 0);
    if (!capk_keep(a, &kept, sizeof kept) || kept.tab < 0 || kept.tab >= TABS || kept.next < 0 ||
        kept.next >= PAST) memset(&kept, 0, sizeof kept);
    int32_t saved;
    if (capk_load_into(a, SEA_FILE, &saved, sizeof saved) && saved >= 900 && saved <= 1100) sea = saved;
    has[AIR] = !capk_sensor_start(a, ASENSOR_TYPE_PRESSURE, 200000, on_air);
    open_tab(a, kept.tab == AIR && !has[AIR] ? COMPASS : kept.tab);
    if (a->activity) ANativeActivity_setWindowFlags(a->activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
}

/* ------------------------------------------------------------------ layout */

typedef struct {
    capk_box tab[TABS], theme;
    capk_box read;                      /* the numbers */
    capk_box pic;                       /* the dial, the glass or the graph */
    capk_box less, sea, more;           /* AIR: the pressure at sea level, under the graph */
    capk_box key;
} layout;

static int scale(const capk_app *a) { return capk_dp(a, 2); }

static layout lay(const capk_app *a)
{
    layout L;
    int g = capk_dp(a, 8), s = scale(a), bh = capk_dp(a, 44), kh = capk_dp(a, 48);
    capk_box S = capk_inset(capk_safe(a), g);
    int tw = CAPK_THEME_W * s + g, tabs = has[AIR] ? TABS : TABS - 1;
    L.theme = (capk_box){ S.x + S.w - tw, S.y, tw, bh };
    capk_box row = { S.x, S.y, S.w - tw - g, bh };
    for (int i = 0; i < TABS; i++) L.tab[i] = i < tabs ? capk_cell(row, i, tabs, g) : (capk_box){ 0 };
    int y = S.y + bh + g, h = S.y + S.h - y;
    if (S.w > S.h) {                                /* the picture at the left, the rest beside it */
        int w = h < S.w / 2 ? h : S.w / 2;
        if (kept.tab == AIR) w = S.w / 2;
        L.pic = (capk_box){ S.x, y, w, h };
        int x = S.x + w + 2 * g;
        L.read = (capk_box){ x, y, S.x + S.w - x, h - kh - g };
        L.key = (capk_box){ x, S.y + S.h - kh, S.x + S.w - x, kh };
    } else {
        int rh = capk_dp(a, 136);
        if (rh > h / 3) rh = h / 3;
        L.read = (capk_box){ S.x, y, S.w, rh };
        L.key = (capk_box){ S.x + S.w / 4, S.y + S.h - kh, S.w - S.w / 4 * 2, kh };
        L.pic = (capk_box){ S.x, y + rh + g, S.w, L.key.y - g - (y + rh + g) };
    }
    int by = L.pic.y + L.pic.h - bh;
    L.less = (capk_box){ L.pic.x, by, kh, bh };
    L.more = (capk_box){ L.pic.x + L.pic.w - kh, by, kh, bh };
    L.sea = (capk_box){ L.pic.x + kh + g, by, L.pic.w - 2 * (kh + g), bh };
    return L;
}

/* ------------------------------------------------------------------ draw */

typedef struct {
    uint32_t bg, face, rim, ink, dim, key, on, on_ink, north, good, liquid, warn, mark;
} palette;
static const palette light = {
    .bg = RGB(236, 238, 241), .face = RGB(252, 252, 253), .rim = RGB(196, 202, 210), .ink = RGB(32, 38, 46),
    .dim = RGB(104, 112, 124), .key = RGB(212, 217, 224), .on = RGB(44, 62, 88), .on_ink = RGB(255, 255, 255),
    .north = RGB(212, 48, 44), .good = RGB(46, 150, 84), .liquid = RGB(92, 164, 214), .warn = RGB(186, 84, 0),
    .mark = RGB(32, 112, 200),
};
static const palette dark = {
    .bg = RGB(16, 19, 24), .face = RGB(28, 33, 41), .rim = RGB(66, 74, 88), .ink = RGB(232, 236, 241),
    .dim = RGB(142, 151, 165), .key = RGB(42, 49, 60), .on = RGB(188, 206, 232), .on_ink = RGB(18, 24, 34),
    .north = RGB(240, 78, 70), .good = RGB(82, 196, 122), .liquid = RGB(34, 92, 138), .warn = RGB(255, 170, 74),
    .mark = RGB(98, 170, 250),
};

/* s in the middle of b's width, at y, smaller if it would be too wide; returns the y below it */
static int line(capk_canvas *c, capk_font *f, capk_box b, int y, int px, uint32_t color, const char *s)
{
    int w = capk_font_width(f, px, s), high = capk_font_line(f, px);
    if (w > b.w) {
        int smaller = px * b.w / w;
        y += capk_font_ascent(f, px) - capk_font_ascent(f, smaller);
        px = smaller;
        w = capk_font_width(f, px, s);
    }
    capk_font_text(c, f, b.x + (b.w - w) / 2, y, px, color, s);
    return y + (high > 0 ? high : px);
}

/* the number, what it is, and a third line (or NULL) */
static void readings(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const char *number,
                     uint32_t color, const char *what, const char *more, uint32_t more_color)
{
    int big = capk_dp(a, 54), small = capk_dp(a, 16);
    int all = capk_font_line(bold, big) + 2 * capk_font_line(sans, small);
    if (all > b.h) {
        big = big * b.h / all;
        small = small * b.h / all;
        all = b.h;
    }
    int y = line(c, bold, b, b.y + (b.h - all) / 2, big, color, number);
    y = line(c, sans, b, y, small, p->dim, what);
    if (more) line(c, sans, b, y, small, more_color, more);
}

typedef struct { point at; float r; } circle;

static circle dial_in(capk_box b)
{
    float r = (float)(b.w < b.h ? b.w : b.h) / 2;
    return (circle){ { (float)b.x + (float)b.w / 2, (float)b.y + (float)b.h / 2 }, r };
}
/* the point that far from the middle (1: on the edge), deg clockwise from the top */
static point on_dial(circle d, float far, float deg)
{
    float t = deg / 57.29578f;
    return (point){ d.at.x + d.r * far * sinf(t), d.at.y - d.r * far * cosf(t) };
}
static void arrow(capk_canvas *c, circle d, float tip, float tail, float half, float deg, uint32_t color)
{
    point t = on_dial(d, tail, deg);
    float x = cosf(deg / 57.29578f) * half * d.r, y = sinf(deg / 57.29578f) * half * d.r;
    point p[3] = { on_dial(d, tip, deg), { t.x + x, t.y + y }, { t.x - x, t.y - y } };
    shape_fill(c, p, 3, color);
}
static void centered(capk_canvas *c, capk_font *f, point at, int px, uint32_t color, const char *s)
{
    int w = capk_font_width(f, px, s);
    /* capitals and digits are 0.71 em high */
    float y = at.y + 0.355f * (float)px - (float)capk_font_ascent(f, px);
    capk_font_text(c, f, (int)lroundf(at.x - (float)w / 2), (int)lroundf(y), px, color, s);
}
static void face(capk_canvas *c, const capk_app *a, const palette *p, circle d)
{
    shape_disc(c, d.at, d.r, p->rim);
    shape_disc(c, d.at, d.r - (float)capk_dp(a, 2), p->face);
}

static void draw_compass(capk_canvas *c, const capk_app *a, const palette *p, layout L)
{
    char number[32], what[64], more[64];
    float h = now_heading();
    snprintf(number, sizeof number, "%d\302\260 %s", (int)lroundf(h) % 360, wind(h));
    int n = snprintf(what, sizeof what, "magnetic north");
    if (heading_error > 0.5f)
        n += snprintf(what + n, sizeof what - (size_t)n, " \302\261%.0f\302\260", (double)heading_error);
    if (field.t) snprintf(what + n, sizeof what - (size_t)n, ", field %.0f \302\265T", (double)field.value);
    uint32_t color = p->warn;
    int off = kept.marked[COMPASS] ? (int)lroundf(turn_to(h, kept.bearing)) : 0;
    *more = 0;
    /* the earth's field is 22 to 67 uT */
    if (field.t && (field.value < 18 || field.value > 80)) snprintf(more, sizeof more, "a magnet or iron is near");
    else if ((field.t && field_status <= ASENSOR_STATUS_ACCURACY_LOW) || heading_error > 20)
        snprintf(more, sizeof more, "not exact: move the phone in a figure of 8");
    else if (kept.marked[COMPASS]) {
        color = p->mark;
        if (abs(off) <= 2) snprintf(more, sizeof more, "at the mark");
        else snprintf(more, sizeof more, "the mark is %d\302\260 to the %s", abs(off), off > 0 ? "right" : "left");
    }
    readings(c, a, p, L.read, number, p->ink, what, *more ? more : NULL, color);

    capk_access(c, L.pic, CAPK_PICTURE, "The compass");       /* not what is on the dial, piece by piece */

    /* above the dial, what points ahead */
    int tip = capk_dp(a, 14);
    L.pic.y += tip;
    L.pic.h -= tip;
    circle d = dial_in(L.pic);
    face(c, a, p, d);
    for (int b = 0; b < 360; b += 5) {
        int main = b % 90 == 0, mid = b % 30 == 0;
        shape_line(c, on_dial(d, 0.96f, (float)b - h), on_dial(d, main ? 0.84f : mid ? 0.87f : 0.91f, (float)b - h),
                   d.r * (main ? 0.018f : mid ? 0.013f : 0.007f), b == 0 ? p->north : mid ? p->ink : p->dim);
        char s[8];
        if (main) snprintf(s, sizeof s, "%s", wind((float)b));
        else snprintf(s, sizeof s, "%d", b);
        if (mid) centered(c, main ? bold : sans, on_dial(d, main ? 0.70f : 0.75f, (float)b - h),
                          (int)(d.r * (main ? 0.19f : 0.1f)), b == 0 ? p->north : main ? p->ink : p->dim, s);
    }
    arrow(c, d, 0.52f, 0, 0.075f, -h, p->north);
    arrow(c, d, 0.52f, 0, 0.075f, 180 - h, p->rim);
    shape_disc(c, d.at, d.r * 0.035f, p->ink);
    if (kept.marked[COMPASS]) arrow(c, d, 0.86f, 0.99f, 0.05f, kept.bearing - h, p->mark);
    float k = (float)tip / d.r;
    arrow(c, d, 1 - k * 0.1f, 1 + k, k * 0.75f, 0, p->ink);
}

#define GLASS 10                        /* lying: so many degrees off, and the bubble is at the edge */

static void draw_level(capk_canvas *c, const capk_app *a, const palette *p, layout L)
{
    char number[32], what[64];
    level l = now_level();
    int good = l.off < 0.25f;
    snprintf(number, sizeof number, "%.1f\302\260", (double)l.off);
    if (l.flat)
        snprintf(what, sizeof what, "%s %.1f\302\260 up, %s %.1f\302\260 up", l.right < 0 ? "left" : "right",
                 (double)fabsf(l.right), l.top < 0 ? "bottom" : "top", (double)fabsf(l.top));
    else snprintf(what, sizeof what, "%s", good ? "upright" : l.lean > 0 ? "leans to the left" : "leans to the right");
    readings(c, a, p, L.read, number, good ? p->good : p->ink, what,
             kept.marked[LEVEL] ? "from the zero that you set" : NULL, p->mark);

    circle d = dial_in(L.pic);
    face(c, a, p, d);
    float thin = (float)capk_dp(a, 1.5f);
    uint32_t wet = good ? p->good : p->liquid;
    if (l.flat) {
        float r = 0.15f, far = l.off / GLASS;
        for (int i = 2; i >= 0; i--) {              /* 5 degrees, 2.5, and where the bubble goes */
            float ring = d.r * (i ? (float)i * 0.25f * (1 - r) + r : r + 0.02f);
            shape_disc(c, d.at, ring, i ? p->rim : p->ink);
            shape_disc(c, d.at, ring - thin, p->face);
        }
        shape_line(c, on_dial(d, 0.97f, 90), on_dial(d, 0.97f, 270), thin, p->rim);
        shape_line(c, on_dial(d, 0.97f, 0), on_dial(d, 0.97f, 180), thin, p->rim);
        if (far > 1) far = 1;
        shape_disc(c, on_dial(d, far * (0.98f - r), atan2f(l.right, l.top) * 57.29578f), d.r * r, wet);
    } else {
        float t = l.roll / 57.29578f;               /* down, on the screen: up is (sin, -cos) */
        shape_part(c, d.at, d.r - (float)capk_dp(a, 2), d.at, -sinf(t), cosf(t), wet);
        for (int i = 0; i < 4; i++)                 /* where the liquid ends when it is level */
            shape_line(c, on_dial(d, 0.97f, (float)i * 90), on_dial(d, i % 2 ? 0.6f : 0.85f, (float)i * 90),
                       2 * thin, p->ink);
    }
}

static void draw_graph(capk_canvas *c, const capk_app *a, const palette *p, capk_box b)
{
    int32_t now = (int32_t)(air.t / 1000000000);
    float low = INFINITY, high = -INFINITY;
    for (int i = 0; i < PAST; i++) {
        int32_t ago = now - kept.past[i].t;
        if (!kept.past[i].t || ago < 0 || ago >= PAST) continue;
        float m = height(kept.past[i].p, (float)sea);
        low = fminf(low, m);
        high = fmaxf(high, m);
    }
    if (low > high) return;
    float room = fmaxf(high - low, 4) - (high - low);       /* 4 m at least, or noise looks like hills */
    low -= room / 2 + 0.5f;
    high += room / 2 + 0.5f;
    int px = capk_dp(a, 13), m = capk_dp(a, 8);
    capk_rect(c, b.x, b.y, b.w, b.h, p->face);
    capk_box in = { b.x + m, b.y + m + 2 * px, b.w - 2 * m, b.h - 2 * m - 4 * px };
    char s[48];
    snprintf(s, sizeof s, "%.0f m", (double)high);
    capk_font_text(c, sans, in.x, b.y + m, px, p->dim, s);
    snprintf(s, sizeof s, "%.0f m, the last 5 minutes", (double)low);
    capk_font_text(c, sans, in.x, b.y + b.h - m - px * 5 / 4, px, p->dim, s);
    point last = { 0 };
    int32_t last_t = 0;
    for (int i = 0; i < PAST; i++) {                        /* from the oldest one on */
        int k = (kept.next + i) % PAST;
        int32_t t = kept.past[k].t, ago = now - t;
        if (!t || ago < 0 || ago >= PAST) continue;
        point at = { (float)(in.x + in.w) - (float)ago * (float)in.w / PAST,
                     (float)in.y + (high - height(kept.past[k].p, (float)sea)) / (high - low) * (float)in.h };
        /* a gap in it is while the app was not open */
        if (last_t && t - last_t <= 3) shape_line(c, last, at, (float)capk_dp(a, 2), p->mark);
        last = at;
        last_t = t;
    }
    shape_disc(c, last, (float)capk_dp(a, 4), p->mark);
}

static void draw_air(capk_canvas *c, const capk_app *a, const palette *p, layout L)
{
    char number[32], what[64], more[64];
    float m = height(air.value, (float)sea);
    snprintf(number, sizeof number, "%.1f hPa", (double)air.value);
    snprintf(what, sizeof what, "%.0f m %s sea level", (double)fabsf(m), m < 0 ? "below" : "above");
    snprintf(more, sizeof more, "%+.1f m since the mark",
             (double)(m - height(kept.pressure, (float)sea)));
    readings(c, a, p, L.read, number, p->ink, what, kept.marked[AIR] ? more : NULL, p->mark);
    int g = capk_dp(a, 8);
    draw_graph(c, a, p, (capk_box){ L.pic.x, L.pic.y, L.pic.w, L.less.y - g - L.pic.y });
    capk_button(c, L.less, scale(a), p->key, p->ink, "-");
    capk_access_is(0, "Less pressure at sea level");
    capk_button(c, L.more, scale(a), p->key, p->ink, "+");
    capk_access_is(0, "More pressure at sea level");
    snprintf(what, sizeof what, "sea level: %d hPa", (int)sea);
    int px = capk_dp(a, 16);
    line(c, sans, L.sea, L.sea.y + (L.sea.h - capk_font_line(sans, px)) / 2, px, p->ink, what);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    static const char *const none[TABS] = { "This phone has no compass", "This phone has no motion sensor", "" };
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    int s = scale(a), tab = kept.tab;
    capk_clear(c, p->bg);
    for (int i = 0; i < TABS; i++)
        if (L.tab[i].w) {
            capk_button_fit(c, a, L.tab[i], s, i == tab ? p->on : p->key,
                            i == tab ? p->on_ink : p->ink, tab_names[i]);
            capk_access_is(i == tab ? CAPK_CHOSEN : 0, NULL);
        }
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);
    if (!has[tab]) {
        line(c, sans, capk_safe(a), L.pic.y, capk_dp(a, 18), p->dim, none[tab]);
        return;
    }
    if (!heard[tab]) return;                                /* for some 50 ms */
    (tab == COMPASS ? draw_compass : tab == LEVEL ? draw_level : draw_air)(c, a, p, L);
    static const char *const keys[TABS][2] = {
        { "MARK", "CLEAR MARK" }, { "SET ZERO", "CLEAR ZERO" }, { "MARK", "CLEAR MARK" } };
    capk_button_fit(c, a, L.key, s, p->key, p->ink, keys[tab][kept.marked[tab]]);
}

/* ------------------------------------------------------------------ input */

static void mark(void)
{
    int on = kept.marked[kept.tab] = !kept.marked[kept.tab];
    if (kept.tab == COMPASS) kept.bearing = now_heading();
    else if (kept.tab == AIR) kept.pressure = air.value;
    else {
        kept.zero = (level_zero){ 0 };
        if (on) zero_at(&kept.zero, now_up(), lying);
    }
    LOGI("compass: %s %s", tab_names[kept.tab], on ? "marked" : "mark cleared");
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    for (int i = 0; i < TABS; i++)
        if (i != kept.tab && capk_inside(L.tab[i], x, y)) { open_tab(a, i); return 1; }
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (!has[kept.tab] || !heard[kept.tab]) return 1;
    else if (capk_inside(L.key, x, y)) mark();
    else if (kept.tab == AIR && (capk_inside(L.less, x, y) || capk_inside(L.more, x, y))) {
        int32_t next = sea + (capk_inside(L.more, x, y) ? 1 : -1);
        if (next >= 900 && next <= 1100) sea = next;
        capk_save(a, SEA_FILE, &sea, sizeof sea);
    }
    capk_redraw(a);
    return 1;
}
