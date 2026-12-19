/* Host-side test of apps/compass under ASan/UBSan, all of it: main.c is in here, with the sensors,
 * the touches and the screen faked. The phone is held in ways that are known, the events a real one
 * would send are worked out from that, and what the app makes of them must say the same.
 *   compass_test DIR SANS BOLD      its screens go to DIR/NAME.png */
#define TEST "compass"
#include "check.h"
#include "../apps/compass/main.c"
#include "../tools/png.h"
#include <android/font.h>
#include <android/font_matcher.h>
#include <stdbool.h>

static const char *dir, *font_path[2];
static int rotation, redraws, flags_set;
static int missing[32];                             /* sensor types that this phone lacks */
static capk_sensor_fn *on[32];
static int64_t clock_ns = 5000000000000;            /* the events' time */

/* ---- the runtime and Android */
int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
int capk_sensor_start(capk_app *a, int type, int period_us, capk_sensor_fn *fn)
{
    (void)a; (void)period_us;
    if (missing[type]) return -1;
    on[type] = fn;
    return 0;
}
void capk_sensor_stop(capk_app *a, int type) { (void)a; on[type] = NULL; }
int capk_rotation(capk_app *a) { (void)a; return rotation; }
void capk_redraw(capk_app *a) { (void)a; redraws++; }
void capk_set_theme(capk_app *a, int theme) { a->theme = theme % 3; a->dark = a->theme == CAPK_DARK; }
void ANativeActivity_setWindowFlags(ANativeActivity *a, uint32_t add, uint32_t remove) { (void)a; (void)remove; flags_set |= (int)add; }

struct AFont { int bold; };
struct AFontMatcher { struct AFont font; };
static struct AFontMatcher matcher;
AFontMatcher *AFontMatcher_create(void) { return &matcher; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)i; m->font.bold = w > 500; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text, const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)text; (void)n; (void)run;
    return &matcher.font;
}
uint16_t AFont_getWeight(const AFont *f) { return f->bold ? 700 : 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { return font_path[f->bold]; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

static char state[sizeof kept];                     /* what Android keeps over a restart */
static int have_state;
int capk_keep(capk_app *a, void *s, size_t n) { (void)a; if (have_state) memcpy(s, state, n); return have_state; }
static int32_t sea_file;
int capk_save(capk_app *a, const char *name, const void *d, size_t n) { (void)a; (void)name; memcpy(&sea_file, d, n); return 0; }
int capk_load_into(capk_app *a, const char *name, void *d, size_t n)
{
    (void)a; (void)name;
    if (sea_file) memcpy(d, &sea_file, n);
    return sea_file != 0;
}

struct AInputEvent { float x, y; };
int32_t AInputEvent_getType(const AInputEvent *e) { (void)e; return AINPUT_EVENT_TYPE_MOTION; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { (void)e; return AMOTION_EVENT_ACTION_DOWN; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)i; return e->x; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)i; return e->y; }

/* ---- the phone */
static ANativeActivity activity;
static capk_app app = { .activity = &activity, .dpi = 420 };
static capk_canvas screen;

static void size(int w, int h, int top, int bottom, int left, int right)
{
    app.width = w; app.height = h;
    app.safe_top = top; app.safe_bottom = bottom; app.safe_left = left; app.safe_right = right;
    free(screen.px);
    screen = (capk_canvas){ malloc((size_t)w * (size_t)h * 4), w, h, w };
}
static void upright(void) { size(1080, 2400, 120, 60, 0, 0); rotation = 0; }

/* draws, and checks that the buttons lie in the safe area and not on each other */
static void draw(void)
{
    capk_box safe = capk_safe(&app), b, o;
    const char *label, *other;
    capk__ui_frame();
    app_draw(&app, &screen);
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        CHECK(b.x >= safe.x && b.y >= safe.y && b.x + b.w <= safe.x + safe.w && b.y + b.h <= safe.y + safe.h,
              "%s is outside the safe area, at %dx%d", label, app.width, app.height);
        for (int k = 0; k < i && capk__ui_drawn(k, &o, &other); k++)
            CHECK(b.x >= o.x + o.w || o.x >= b.x + b.w || b.y >= o.y + o.h || o.y >= b.y + b.h,
                  "%s lies on %s, at %dx%d", label, other, app.width, app.height);
    }
}
static void shot(const char *name)
{
    char path[512];
    draw();
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    if (png_write(path, screen.px, screen.w, screen.h, screen.stride, 0)) perror(path);
}
static int press(const char *want)
{
    capk_box b;
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++)
        if (!strcmp(label, want)) {
            AInputEvent e = { (float)(b.x + b.w / 2), (float)(b.y + b.h / 2) };
            return app_input(&app, &e);
        }
    return 0;
}

/* how it is held: a rotation from the device's axes to east, north and up */
typedef struct { double m[3][3]; } pose;
static pose times(pose a, pose b)
{
    pose r;
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) {
            r.m[i][k] = 0;
            for (int j = 0; j < 3; j++) r.m[i][k] += a.m[i][j] * b.m[j][k];
        }
    return r;
}
/* by deg about the axis (0 x, 1 y, 2 z), counterclockwise seen from its tip */
static pose about(int axis, double deg)
{
    double c = cos(deg * M_PI / 180), s = sin(deg * M_PI / 180);
    int i = (axis + 1) % 3, k = (axis + 2) % 3;
    pose r = { { { 0 } } };
    r.m[axis][axis] = 1;
    r.m[i][i] = r.m[k][k] = c;
    r.m[i][k] = -s;
    r.m[k][i] = s;
    return r;
}
/* facing a bearing, the top raised by pitch (0 flat, 90 standing), then turned to the left in its own
   plane by roll */
static pose held(double bearing, double pitch, double roll)
{
    return times(times(about(2, -bearing), about(0, pitch)), about(2, roll));
}

static void quaternion(pose p, float q[4])
{
    /* from the largest of the four, so that no division is by almost 0 */
    double (*m)[3] = p.m, t = m[0][0] + m[1][1] + m[2][2], v[4] = { m[0][0], m[1][1], m[2][2], t };
    int big = 0;
    for (int i = 1; i < 4; i++) if (v[i] > v[big]) big = i;
    double s = sqrt(1 + 2 * v[big] - t) * 2, r[4];
    if (big == 3) {
        s = sqrt(1 + t) * 2;
        r[0] = (m[2][1] - m[1][2]) / s; r[1] = (m[0][2] - m[2][0]) / s; r[2] = (m[1][0] - m[0][1]) / s; r[3] = s / 4;
    } else {
        int i = big, j = (i + 1) % 3, k = (i + 2) % 3;
        r[i] = s / 4;
        r[j] = (m[j][i] + m[i][j]) / s;
        r[k] = (m[k][i] + m[i][k]) / s;
        r[3] = (m[k][j] - m[j][k]) / s;
    }
    for (int i = 0; i < 4; i++) q[i] = (float)r[i];
}

static void event(int type, float x, float y, float z, float w, float v, int status)
{
    if (!on[type]) return;
    ASensorEvent e = { .type = type, .timestamp = clock_ns };
    e.u.data[0] = x; e.u.data[1] = y; e.u.data[2] = z; e.u.data[3] = w; e.u.data[4] = v;
    if (type == ASENSOR_TYPE_MAGNETIC_FIELD) e.u.vector.status = (int8_t)status;
    on[type](&app, &e);
}
static float ut = 48, hpa = 1010;
static int accuracy = ASENSOR_STATUS_ACCURACY_HIGH;
static float uncertain = 0.1f;                      /* the heading's error, rad */
/* held still in this way for secs */
static void hold(pose p, double secs)
{
    float q[4];
    quaternion(p, q);
    const float g = ASENSOR_STANDARD_GRAVITY;
    for (int i = 0; i < (int)(secs * 50); i++, clock_ns += 20000000) {
        event(ASENSOR_TYPE_ROTATION_VECTOR, q[0], q[1], q[2], q[3], uncertain, 0);
        event(ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR, q[0], q[1], q[2], q[3], 0, 0);
        /* up, seen from the device */
        event(ASENSOR_TYPE_ACCELEROMETER, (float)p.m[2][0] * g, (float)p.m[2][1] * g, (float)p.m[2][2] * g, 0, 0, 0);
        if (i % 5 == 0) event(ASENSOR_TYPE_MAGNETIC_FIELD, 0, ut * 0.6f, ut * -0.8f, 0, 0, accuracy);
        if (i % 10 == 0) event(ASENSOR_TYPE_PRESSURE, hpa, 0, 0, 0, 0, 0);
    }
}
static double apart(double a, double b) { return fabs(remainder(a - b, 360)); }

/* ---- the tests */
static void test_heading(void)
{
    for (int turn = 0; turn < 360; turn += 90)
        for (int b = 0; b < 360; b += 15)
            for (int pitch = -30; pitch <= 120; pitch += 10) {
                /* on a turned screen, the device is turned the other way in the hand */
                float q[4], h;
                quaternion(held(b, pitch, turn), q);
                h = heading(q, turn);
                CHECK(h >= 0 && h <= 360 && apart(h, b) < 0.1, "facing %d, raised %d, screen at %d: heading %.2f", b,
                      pitch, turn, (double)h);
            }
    float q[4];
    quaternion(held(80, 10, 0), q);
    for (int i = 0; i < 4; i++) q[i] = -q[i];           /* the same attitude */
    CHECK(apart(heading(q, 0), 80) < 0.1, "the negative quaternion: %.2f", (double)heading(q, 0));

    static const struct { float b; const char *name; } winds[] = {
        { 0, "N" }, { 22, "N" }, { 23, "NE" }, { 90, "E" }, { 135, "SE" }, { 180, "S" }, { 247, "SW" },
        { 270, "W" }, { 337, "NW" }, { 338, "N" }, { 360, "N" } };
    for (size_t i = 0; i < sizeof winds / sizeof *winds; i++)
        CHECK(!strcmp(wind(winds[i].b), winds[i].name), "%.0f is %s", (double)winds[i].b, wind(winds[i].b));
    CHECK(turn_to(350, 10) == 20 && turn_to(10, 350) == -20 && turn_to(0, 180) == 180 && turn_to(90, 90) == 0,
          "turns: %.0f %.0f", (double)turn_to(350, 10), (double)turn_to(10, 350));
}

static vec up_of(pose p) { return (vec){ (float)p.m[2][0] * 9.8f, (float)p.m[2][1] * 9.8f, (float)p.m[2][2] * 9.8f }; }
static int near(double a, double b) { return fabs(a - b) < 0.02; }

static void test_levels(void)
{
    level_zero zero = { 0 };
    for (int turn = 0; turn < 360; turn += 90) {
        pose r = about(2, turn);
        level l = level_of(up_of(times(about(0, 3), r)), zero, turn, 1);            /* the screen's top raised */
        CHECK(l.flat && near(l.top, 3) && near(l.right, 0) && near(l.off, 3),
              "top 3 up, screen at %d: top %.2f, right %.2f, off %.2f", turn, (double)l.top, (double)l.right, (double)l.off);
        l = level_of(up_of(times(about(1, -2), r)), zero, turn, 1);                 /* its right edge */
        CHECK(l.flat && near(l.right, 2) && near(l.top, 0) && near(l.off, 2),
              "right 2 up, screen at %d: top %.2f, right %.2f, off %.2f", turn, (double)l.top, (double)l.right, (double)l.off);
        for (int lean = -40; lean <= 40; lean += 10) {
            l = level_of(up_of(held(33, 90, turn + lean)), zero, turn, 1);
            CHECK(!l.flat && near(l.lean, lean) && near(l.off, abs(lean)) && apart(l.roll, lean) < 0.02,
                  "standing, leaning %d, screen at %d: lean %.2f, roll %.2f", lean, turn, (double)l.lean, (double)l.roll);
            /* a screen that does not turn with it */
            l = level_of(up_of(held(33, 90, turn + lean)), zero, 0, 1);
            CHECK(near(l.lean, lean) && apart(l.roll, turn + lean) < 0.02, "on side %d, the screen not turned: lean %.2f, "
                  "roll %.2f", turn, (double)l.lean, (double)l.roll);
        }
        /* a zero holds for the device, however the screen is turned */
        pose tipped = times(times(about(0, 4), about(1, 2)), r);
        level_zero z = { 0 };
        zero_at(&z, up_of(tipped), 1);
        l = level_of(up_of(tipped), z, turn, 1);
        CHECK(near(l.off, 0) && z.lean == 0, "the zero is level: %.2f", (double)l.off);
        z = (level_zero){ 0 };
        zero_at(&z, up_of(held(0, 80, turn + 5)), 0);
        l = level_of(up_of(held(0, 80, turn + 5)), z, turn, 0);
        CHECK(near(l.off, 0) && z.x == 0, "standing, the zero is level: %.2f", (double)l.off);
        l = level_of(up_of(held(0, 80, turn + 8)), z, turn, 0);
        CHECK(near(l.off, l.lean) && l.lean > 2.8f && l.lean < 3.3f, "3 from the zero: %.2f", (double)l.lean);
    }
    CHECK(level_of(up_of(held(0, 45, 0)), zero, 0, 1).flat && !level_of(up_of(held(0, 45, 0)), zero, 0, 0).flat,
          "at 45 degrees it stays what it was");
    CHECK(level_of((vec){ 0, 0, 0 }, zero, 0, 0).off == 0, "falling");
    CHECK(level_of((vec){ 0, 0, -9.8f }, zero, 0, 1).flat, "on its face");
}

static void test_air(void)
{
    /* the standard atmosphere's table */
    static const struct { float p, m; } table[] = { { 1013.25f, 0 }, { 954.61f, 500 }, { 898.76f, 1000 }, { 701.21f, 3000 } };
    for (int i = 0; i < 4; i++)
        CHECK(fabsf(height(table[i].p, 1013.25f) - table[i].m) < 2, "%.2f hPa is %.1f m", (double)table[i].p,
              (double)height(table[i].p, 1013.25f));
    smooth s = { 0 };
    long long t = 7000000000;
    CHECK(follow(&s, 5, t, 1) == 5, "the first reading is taken as it is");
    for (int i = 0; i < 10; i++) follow(&s, 6, t += 100000000, 1);
    CHECK(fabsf(s.value - 5.632f) < 0.01f, "a second on, 63%% of the way: %.3f", (double)s.value);
    CHECK(follow(&s, 9, t + 3000000000, 1) == 9, "after a gap it starts again");
}

/* the sum of all pixels' parts in white on black is the shape's area */
static double area(void)
{
    double sum = 0;
    for (int i = 0; i < screen.w * screen.h; i++) sum += (screen.px[i] >> 8 & 255) / 255.0;
    return sum;
}
static void test_shapes(void)
{
    size(200, 200, 0, 0, 0, 0);
    const uint32_t white = RGB(255, 255, 255);
    for (int i = 0; i < 40; i++) {
        double t = i * 0.157, c = cos(t), s = sin(t);
        point m = { 100.3f + (float)i * 0.11f, 99.1f };
        capk_clear(&screen, RGB(0, 0, 0));
        shape_line(&screen, (point){ m.x - 60 * (float)c, m.y - 60 * (float)s }, (point){ m.x + 60 * (float)c, m.y + 60 * (float)s }, 5, white);
        CHECK(fabs(area() - 600) < 8, "a line at %.2f covers %.1f of 600", t, area());
        capk_clear(&screen, RGB(0, 0, 0));
        shape_part(&screen, m, 50, m, (float)c, (float)s, white);
        CHECK(fabs(area() - M_PI * 1250) < 20, "half a disc at %.2f covers %.1f of %.1f", t, area(), M_PI * 1250);
        capk_clear(&screen, RGB(0, 0, 0));
        point p[3] = { { m.x + 60 * (float)c, m.y + 60 * (float)s }, { m.x - 20 * (float)s, m.y + 20 * (float)c },
                       { m.x + 20 * (float)s, m.y - 20 * (float)c } };
        shape_fill(&screen, p, 3, white);
        double one = area();
        CHECK(fabs(one - 1200) < 12, "a triangle at %.2f covers %.1f of 1200", t, one);
        point q[3] = { p[2], p[1], p[0] };
        capk_clear(&screen, RGB(0, 0, 0));
        shape_fill(&screen, q, 3, white);
        CHECK(fabs(one - area()) < 1, "the corners' order changes it: %.1f, %.1f", one, area());
    }
    capk_clear(&screen, RGB(0, 0, 0));
    shape_disc(&screen, (point){ 100.5f, 100.5f }, 40, white);
    CHECK(fabs(area() - M_PI * 1600) < 8, "a disc covers %.1f of %.1f", area(), M_PI * 1600);
    /* past every edge of the canvas (ASan looks), and nothing at all */
    for (int i = 0; i < 9; i++) {
        point at = { (float)(i % 3) * 100, (float)(i / 3) * 100 };
        shape_disc(&screen, at, 130, white);
        shape_line(&screen, at, (point){ 500, -400 }, 9, white);
        shape_line(&screen, (point){ -5000, 90 }, at, 3, white);
    }
    capk_clear(&screen, RGB(0, 0, 0));
    shape_disc(&screen, (point){ -300, 900 }, 50, white);
    shape_line(&screen, (point){ 10, 10 }, (point){ 10, 10 }, 5, white);
    CHECK(area() == 0, "shapes outside, or of no size, draw nothing");
}

/* is there a pixel of this color within r of the place */
static int seen(uint32_t color, point at, int r)
{
    for (int y = (int)at.y - r; y <= (int)at.y + r; y++)
        for (int x = (int)at.x - r; x <= (int)at.x + r; x++)
            if (x >= 0 && y >= 0 && x < screen.w && y < screen.h && screen.px[y * screen.w + x] == color) return 1;
    return 0;
}

static void test_app(void)
{
    upright();
    app_init(&app);
    CHECK(flags_set & AWINDOW_FLAG_KEEP_SCREEN_ON, "the screen does not stay on");
    CHECK(on[ASENSOR_TYPE_ROTATION_VECTOR] && on[ASENSOR_TYPE_MAGNETIC_FIELD] && on[ASENSOR_TYPE_PRESSURE] &&
          !on[ASENSOR_TYPE_ACCELEROMETER], "COMPASS has not its sensors on, and only those");
    draw();                                             /* before any event */
    hold(held(247, 20, 0), 1);
    CHECK(apart(now_heading(), 247) < 0.2, "heading %.1f, held at 247", (double)now_heading());
    shot("compass");
    layout L = lay(&app);
    L.pic.y += capk_dp(&app, 14);
    L.pic.h -= capk_dp(&app, 14);
    circle d = dial_in(L.pic);
    CHECK(seen(light.north, on_dial(d, 0.4f, -247), 2) && !seen(light.north, on_dial(d, 0.4f, -67), 2),
          "the needle does not point north");
    redraws = 0;
    hold(held(247, 20, 0), 2);
    CHECK(redraws == 0, "held still, it draws %d times", redraws);
    hold(held(1, 0, 0), 1);
    hold(held(359, 0, 0), 1);
    CHECK(apart(now_heading(), 359) < 0.2, "over north: heading %.1f", (double)now_heading());

    NEED(press("MARK"), "no MARK button");
    hold(held(325, 0, 0), 1);
    app.dark = 1;
    shot("compass-mark");
    CHECK(seen(dark.mark, on_dial(d, 0.93f, 34), 2), "the mark is not at the right");
    ut = 130;
    hold(held(325, 0, 0), 3);
    shot("compass-magnet");
    ut = 48;
    accuracy = 0;
    hold(held(325, 0, 0), 3);
    shot("compass-inexact");
    capk_box b = lay(&app).read;
    CHECK(seen(dark.warn, (point){ (float)(b.x + b.w / 2), (float)(b.y + b.h / 2) }, b.h / 2), "no word of a low accuracy");
    accuracy = 3;
    hold(held(325, 0, 0), 1);
    draw();
    CHECK(!seen(dark.warn, (point){ (float)(b.x + b.w / 2), (float)(b.y + b.h / 2) }, b.h / 2), "a warning for nothing");
    uncertain = 0.52f;
    hold(held(325, 0, 0), 1);
    draw();
    CHECK(seen(dark.warn, (point){ (float)(b.x + b.w / 2), (float)(b.y + b.h / 2) }, b.h / 2), "no word of an error of 30");
    uncertain = 0.1f;
    hold(held(325, 0, 0), 1);
    app.dark = 0;
    NEED(press("CLEAR MARK") && !kept.marked[COMPASS], "CLEAR MARK does not clear it");

    NEED(press("LEVEL"), "no LEVEL tab");
    CHECK(!on[ASENSOR_TYPE_ROTATION_VECTOR] && !on[ASENSOR_TYPE_MAGNETIC_FIELD] && on[ASENSOR_TYPE_PRESSURE] &&
          on[ASENSOR_TYPE_ACCELEROMETER], "LEVEL has not its sensors on, and only those");
    hold(times(about(0, 3), about(1, -4)), 2);
    shot("level-flat");
    d = dial_in(lay(&app).pic);
    CHECK(seen(light.liquid, on_dial(d, 0.5f * 0.83f, 53), 4), "the bubble is not at the upper right");
    CHECK(!seen(light.liquid, d.at, 4), "the bubble is in the middle");
    NEED(press("SET ZERO"), "no SET ZERO button");
    shot("level-zero");
    CHECK(now_level().off < 0.05f && seen(light.good, d.at, 2), "the zero is not level");
    press("CLEAR ZERO");
    CHECK(now_level().off > 4.9f, "the zero is still there");
    hold(held(10, 85, -12), 3);
    shot("level-upright");
    CHECK(!lying && seen(light.liquid, on_dial(d, 0.9f, 82), 2) && !seen(light.liquid, on_dial(d, 0.9f, 74), 2) &&
          seen(light.liquid, on_dial(d, 0.9f, 254), 2) && !seen(light.liquid, on_dial(d, 0.9f, 262), 2),
          "the liquid is not level");

    NEED(press("AIR"), "no AIR tab");
    hold(held(0, 0, 0), 40);
    press("MARK");
    for (int i = 0; i < 60; i++) { hpa -= 0.02f; hold(held(0, 0, 0), 1); }
    hold(held(0, 0, 0), 5);
    shot("air");
    CHECK(fabsf(height(air.value, 1013) - height(kept.pressure, 1013) - 10) < 1, "1.2 hPa less is some 10 m up: %.1f",
          (double)(height(air.value, 1013) - height(kept.pressure, 1013)));
    press("+");
    press("+");
    press("-");
    CHECK(sea == 1014 && sea_file == 1014, "the pressure at the sea: %d, saved %d", (int)sea, (int)sea_file);
    clock_ns += 60000000000;
    hold(held(0, 0, 0), 30);
    app.dark = 1;
    shot("air-gap");
    app.dark = 0;

    /* stopped by Android and started again */
    memcpy(state, &kept, sizeof kept);
    have_state = 1;
    memset(&kept, 0, sizeof kept);
    sea = 1013;
    app_init(&app);
    CHECK(kept.tab == AIR && kept.marked[AIR] && sea == 1014, "a restart forgets the tab, the mark or the sea");

    /* a turned screen, and small and large ones */
    static const int sizes[][6] = { { 2400, 1080, 60, 60, 120, 0 }, { 720, 1280, 50, 0, 0, 0 }, { 640, 480, 0, 0, 0, 0 },
                                    { 1600, 2560, 60, 60, 0, 0 }, { 1080, 900, 100, 60, 0, 0 } };
    for (int i = 0; i < 5; i++)
        for (int tab = 0; tab < TABS; tab++) {
            const int *z = sizes[i];
            size(z[0], z[1], z[2], z[3], z[4], z[5]);
            app.dpi = i == 1 || i == 3 ? 320 : i == 2 ? 240 : 420;
            rotation = i ? 0 : 90;
            press(tab_names[tab]);
            hold(held(100, tab == LEVEL ? 80 : 0, i ? 3 : 93), 1);
            char name[40];
            snprintf(name, sizeof name, "size%d-%d", i, tab);
            shot(name);
            if (tab == COMPASS) CHECK(apart(now_heading(), 97) < 0.3, "screen at %d: heading %.1f", rotation, (double)now_heading());
            if (tab == LEVEL) CHECK(fabsf(now_level().lean - 3) < 0.1f, "screen at %d: lean %.2f", rotation, (double)now_level().lean);
        }

    /* a phone with fewer sensors */
    app.dpi = 420;
    upright();
    missing[ASENSOR_TYPE_ROTATION_VECTOR] = missing[ASENSOR_TYPE_PRESSURE] = 1;
    memset(on, 0, sizeof on);
    app_init(&app);
    CHECK(kept.tab == COMPASS && !press("AIR"), "no barometer, but an AIR tab");
    hold(held(45, 0, 0), 1);
    CHECK(has[COMPASS] && apart(now_heading(), 45) < 0.3, "without a gyroscope: heading %.1f", (double)now_heading());
    missing[ASENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR] = missing[ASENSOR_TYPE_ACCELEROMETER] = 1;
    missing[ASENSOR_TYPE_MAGNETIC_FIELD] = 1;
    memset(on, 0, sizeof on);
    app_init(&app);
    hold(held(45, 0, 0), 1);
    CHECK(!press("MARK") && press("LEVEL") && !press("SET ZERO"), "buttons that no sensor is there for");
    shot("none");
}

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    dir = argv[1];
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    test_heading();
    test_levels();
    test_air();
    test_shapes();
    test_app();
    free(screen.px);
    capk_font_free(sans);
    capk_font_free(bold);
    if (fails) { printf("compass: %d of %d checks failed\n", fails, checks); return 1; }
    printf("ok   compass: %d checks (bearings, levels, heights, shapes, screens)\n", checks);
    return 0;
}
