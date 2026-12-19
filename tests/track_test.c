/* Host-side test of apps/track under ASan/UBSan, all of it: main.c is in here, with the GPS, the touches
 * and the clock faked. Someone walks a way whose length is known, with the error a GPS has, and what the
 * app shows and writes must say the same.
 *   track_test DIR SANS BOLD      its screens go to DIR/NAME.png, its files to DIR/track-files */
#define TEST "track"
#include "check.h"
#include <time.h>
static int fake_clock(clockid_t id, struct timespec *t);
#define clock_gettime fake_clock
#define DOCUMENTS "track-files"                     /* in DIR, the test's working directory */
#include "../apps/track/main.c"
#include "../tools/png.h"
#include <android/font.h>
#include <android/font_matcher.h>
#include <stdbool.h>

static const char *font_path[2];
static int64_t clock_ns = 5000000000000;
static int fake_clock(clockid_t id, struct timespec *t)
{
    (void)id;
    t->tv_sec = (time_t)(clock_ns / 1000000000);
    t->tv_nsec = (long)(clock_ns % 1000000000);
    return 0;
}

/* ---- the runtime and Android */
static capk_location_fn *on_fix;
static int no_gps, granted = 1, switched_on = 1, behind, scans, toasts;
static char noticed[64], opened[128];
int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
int capk_location_start(capk_app *a, int ms, capk_location_fn *fn) { (void)a; (void)ms; on_fix = no_gps ? NULL : fn; return no_gps ? -1 : 0; }
int capk_location_status(int *seen, int *used) { *seen = 21; *used = 12; return granted ? switched_on : -1; }
int capk_location_background(capk_app *a, const capk_notice *n)
{
    (void)a;
    behind = n != NULL;
    snprintf(noticed, sizeof noticed, "%s", n ? n->text : "");
    return 0;
}
int capk_permission(capk_app *a, const char *name, int ask)
{
    (void)a;
    if (ask && !strcmp(name, MAY)) granted = 1;
    return granted;
}
void capk_toast(capk_app *a, const char *text) { (void)a; (void)text; toasts++; }
int capk_media_scan(capk_app *a, const char *path) { (void)a; (void)path; scans++; return 0; }
int capk_open_url(capk_app *a, const char *url) { (void)a; snprintf(opened, sizeof opened, "%s", url); return 0; }
void capk_redraw(capk_app *a) { (void)a; }
void capk_animate(capk_app *a, int on) { (void)a; (void)on; }
void capk_on_lifecycle(void (*fn)(int)) { (void)fn; }
void capk_set_theme(capk_app *a, int theme) { a->theme = theme % 3; a->dark = a->theme == CAPK_DARK; }
int capk_timer_start(capk_timer *t, int ms, capk_call *fn, void *data) { (void)t; (void)ms; (void)fn; (void)data; return 0; }
void capk_timer_stop(capk_timer *t) { (void)t; }
int64_t capk_now_ns(void) { return clock_ns; }
void AConfiguration_getCountry(AConfiguration *c, char *out) { (void)c; memcpy(out, "GB", 2); }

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
int capk_save(capk_app *a, const char *name, const void *d, size_t n) { (void)a; (void)name; (void)d; (void)n; return 0; }
int capk_load_into(capk_app *a, const char *name, void *d, size_t n) { (void)a; (void)name; (void)d; (void)n; return 0; }

struct AInputEvent { float x, y; int action, key; };
int32_t AInputEvent_getType(const AInputEvent *e) { return e->key ? AINPUT_EVENT_TYPE_KEY : AINPUT_EVENT_TYPE_MOTION; }
int32_t AInputEvent_getSource(const AInputEvent *e) { (void)e; return AINPUT_SOURCE_TOUCHSCREEN; }
int32_t AMotionEvent_getAction(const AInputEvent *e) { return e->action; }
float AMotionEvent_getX(const AInputEvent *e, size_t i) { (void)i; return e->x; }
float AMotionEvent_getY(const AInputEvent *e, size_t i) { (void)i; return e->y; }
float AMotionEvent_getAxisValue(const AInputEvent *e, int32_t axis, size_t i) { (void)e; (void)axis; (void)i; return 0; }
int64_t AMotionEvent_getEventTime(const AInputEvent *e) { (void)e; return clock_ns; }
int32_t AKeyEvent_getKeyCode(const AInputEvent *e) { return e->key; }
int32_t AKeyEvent_getAction(const AInputEvent *e) { return e->action; }

/* ---- the phone */
static ANativeActivity activity;
static capk_app fake = { .activity = &activity, .dpi = 420 };
static capk_canvas screen;

static void size(int w, int h, int top, int bottom, int left, int right)
{
    fake.width = w; fake.height = h;
    fake.safe_top = top; fake.safe_bottom = bottom; fake.safe_left = left; fake.safe_right = right;
    free(screen.px);
    screen = (capk_canvas){ malloc((size_t)w * (size_t)h * 4), w, h, w };
}
static void upright(void) { size(1080, 2400, 120, 60, 0, 0); }

/* draws, and checks that the buttons lie in the safe area and not on each other */
static void draw(void)
{
    capk_box safe = capk_safe(&fake), b, o;
    const char *label, *other;
    capk__ui_frame();
    app_draw(&fake, &screen);
    for (int i = 0; capk__ui_drawn(i, &b, &label); i++) {
        CHECK(b.x >= safe.x && b.y >= safe.y && b.x + b.w <= safe.x + safe.w && b.y + b.h <= safe.y + safe.h,
              "%s is outside the safe area, at %dx%d", label, fake.width, fake.height);
        for (int k = 0; k < i && capk__ui_drawn(k, &o, &other); k++)
            CHECK(b.x >= o.x + o.w || o.x >= b.x + b.w || b.y >= o.y + o.h || o.y >= b.y + b.h,
                  "%s lies on %s, at %dx%d", label, other, fake.width, fake.height);
    }
}
static void shot(const char *name)
{
    char path[512];
    draw();
    snprintf(path, sizeof path, "%s.png", name);
    if (png_write(path, screen.px, screen.w, screen.h, screen.stride, 0)) perror(path);
}
static void touch(int x, int y)
{
    AInputEvent e = { (float)x, (float)y, AMOTION_EVENT_ACTION_DOWN, 0 };
    app_input(&fake, &e);
    clock_ns += 50000000;
    e.action = AMOTION_EVENT_ACTION_UP;
    app_input(&fake, &e);
}
static int shown(const char *want, capk_box *b)
{
    const char *label;
    draw();
    for (int i = 0; capk__ui_drawn(i, b, &label); i++) if (!strcmp(label, want)) return 1;
    return 0;
}
static int press(const char *want)
{
    capk_box b;
    if (!shown(want, &b)) return 0;
    touch(b.x + b.w / 2, b.y + b.h / 2);
    return 1;
}
static int go_back(void)
{
    AInputEvent e = { 0, 0, AKEY_EVENT_ACTION_UP, AKEYCODE_BACK };
    return app_input(&fake, &e);
}

/* ---- the walker: m east and north of the meridian line in Greenwich */
static const spot home = { 51.4779, -0.0015, 0 };
static double noise(void) { return (rand() % 2001 - 1000) / 1000.0; }
static void fix(double east, double north, float accuracy, double off)
{
    capk_place p = { .accuracy = accuracy, .altitude = 46 + (float)(north / 40), .speed = 1.4f, .bearing = NAN };
    clock_ns += 1000000000;
    p.lat = home.lat + (north + off * noise()) / (6371008.8 * M_PI / 180);
    p.lon = home.lon + (east + off * noise()) / (6371008.8 * M_PI / 180 * cos(home.lat * M_PI / 180));
    p.ms = 1797700000000 + clock_ns / 1000000;
    p.ns = clock_ns;
    on_fix(&fake, &p);
}

/* ---- the tests */
static void test_sums(void)
{
    spot a = { 0, 0, NAN }, b = { 0, 1, NAN }, c = { 52.5, 13.4, NAN }, d = { 48.85, 2.35, NAN };
    double east, north;
    CHECK(fabs(track_between(a, b) - 111195) < 1, "a degree of the equator is %.0f m", track_between(a, b));
    CHECK(fabs(track_between(c, d) - 878000) < 2000, "Berlin to Paris is %.0f m", track_between(c, d));
    track_flat((spot){ 0, 179.9999, 0 }, (spot){ 0, -179.9999, 0 }, &east, &north);
    CHECK(fabs(east - 22.2) < 0.1 && north == 0, "over the date line it is %.1f m", east);
    char s[32];
    miles = 0;
    for (double least = 0.3; least < 1e6; least *= 1.07)
        for (miles = 0; miles < 2; miles++) {
            double g = grid_of(least, s, sizeof s);
            CHECK(g >= least * 0.999 && g < least * (miles ? 12 : 2.6), "a grid of %s for %.1f m", s, least);
        }
    miles = 0;
}

static int by_itself, others;
static void on_files(void)
{
    by_itself = others = 0;
    list_files();
    for (int i = 0; i < nlist; i++) if (list[i].name[0] == '2') by_itself++; else others++;
}

static void test_walk(void)
{
    char path[512], text[128];
    double length;
    int secs;
    capk_box b;
    app_init(&fake);
    granted = allowed = 0;
    NEED(press("ALLOW"), "no ALLOW without the permission");
    allowed = capk_permission(&fake, MAY, 0);
    shot("looking");
    CHECK(shown("RECORD", &b) && !shown("MAPS", &b), "before a place is known: no RECORD, or MAPS");
    switched_on = 0;
    shot("off");
    switched_on = 1;
    fix(0, 0, 4, 0);
    shot("here");
    NEED(press("MAPS"), "no MAPS for a known place");
    CHECK(!strcmp(opened, "geo:51.477900,-0.001500?q=51.477900,-0.001500"), "MAPS opens %s", opened);

    NEED(press("RECORD") && rec.on && behind, "RECORD does not");
    CHECK(press("TRACKS") && !nlist && go_back() && kept.screen == HERE, "a track that is being recorded is in the list");
    CHECK(!go_back(), "BACK does not leave the app");
    /* not exact enough to begin with; then lying still for 5 minutes */
    fix(40, 40, 35, 0);
    fix(40, 40, NAN, 0);
    CHECK(!rec.way.n, "it begins with an inexact place");
    for (int i = 0; i < 300; i++) fix(0, 0, 5, 2.5);
    CHECK(rec.way.n == 1 && rec.way.length == 0, "lying still it went %.0f m", rec.way.length);
    /* 400 m east, 300 north, and 500 back, at 1.4 m/s; a place that is far off is told as that */
    for (double m = 0; m < 400; m += 1.4) fix(m, 0, 4, 1.5);
    fix(900, 900, 300, 0);
    for (double m = 0; m < 300; m += 1.4) fix(400, m, 4, 1.5);
    shot("recording");
    CHECK(shown("STOP", &b), "no STOP");
    for (double m = 0; m < 500; m += 1.4) fix(400 - m * 0.8, 300 - m * 0.6, 4, 1.5);
    double went = rec.way.length;
    CHECK(fabs(went - 1200) < 60, "1200 m are %.0f m", went);
    say_length(text, sizeof text, went);
    CHECK(!strcmp(noticed, text), "the notification says %s, not %s", noticed, text);
    CHECK(rec.way.low > 44 && rec.way.low < 47 && rec.way.high > 52 && rec.way.high < 55, "%.1f to %.1f m high",
          (double)rec.way.low, (double)rec.way.high);

    /* the file is whole before it ends, as when the app is killed now */
    path_of(path, sizeof path, rec.name);
    track t = { 0 };
    NEED(!gpx_load(path, &t) && !gpx_about(path, &length, &secs), "the file cannot be read while it is written");
    CHECK(t.n == rec.way.n && fabs(t.length - went) < 1, "it has %d places and %.0f m, not %d and %.0f", t.n, t.length, rec.way.n, went);
    CHECK(fabs(length - went) < 1 && secs > 1100 && secs < 1400, "it says %.0f m in %d s", length, secs);
    track_clear(&t);
    snprintf(text, sizeof text, "tail -n 1 '%.80s' | grep -qx '</gpx>'", path);
    CHECK(!system(text), "it does not end as it should");

    NEED(press("STOP") && !rec.on && !behind && kept.screen == PAST && scans == 1, "STOP does not");
    CHECK(fabs(past.length - went) < 1 && abs(past_secs - secs) < 10, "it shows %.0f m in %d s", past.length, past_secs);
    shot("past");
    CHECK(press("KM"), "no KM");
    shot("miles");
    CHECK(press("MILES"), "no MILES");
    fake.dark = 1;
    shot("past-dark");
    fake.dark = 0;

    /* started again, it shows the same one */
    memcpy(state, &kept, sizeof state);
    have_state = 1;
    track_clear(&past);
    app_init(&fake);
    CHECK(kept.screen == PAST && past.n > 100, "a restart loses it");
    have_state = 0;
}

static void test_list(void)
{
    capk_box b;
    track t = { 0 };
    /* files of others, whole or not: GPX may have its attributes the other way round */
    const char *good = "<gpx><trk><trkseg><trkpt lon='1' lat='2'/><trkpt lon=\"1.5\" lat=\"2.5\"><ele>7</ele></trkpt>"
                       "<trkpt lat=\"95\" lon=\"1\"></trkpt><trkpt lat=\"x\" lon=\"1\"></trkpt></trkseg></trk></gpx>";
    write_file(DIR_NAME "/other.gpx", good, strlen(good));
    write_file(DIR_NAME "/empty.gpx", "", 0);
    write_file(DIR_NAME "/notes.txt", "x", 1);
    on_files();
    CHECK(by_itself == 1 && others == 2, "the list has %d and %d files", by_itself, others);
    CHECK(!gpx_load(DIR_NAME "/other.gpx", &t) && t.n == 1 && t.high == 7, "of the other's file it read %d places", t.n);
    CHECK(gpx_load(DIR_NAME "/empty.gpx", &t) && gpx_load(DIR_NAME "/none.gpx", &t) && t.n == 1, "an empty file is read");
    track_clear(&t);
    /* what is cut off anywhere, or has a byte changed, must not be read outside of itself */
    char path[512], *text = malloc(4096), save;
    path_of(path, sizeof path, kept.name);
    FILE *f = fopen(path, "rb");
    size_t n = f ? fread(text, 1, 1500, f) : 0;
    if (f) fclose(f);
    for (size_t k = 0; k < n; k += 7) {
        double length;
        int secs;
        write_file(DIR_NAME "/empty.gpx", text, k);
        gpx_load(DIR_NAME "/empty.gpx", &t);
        gpx_about(DIR_NAME "/empty.gpx", &length, &secs);
        save = text[k];
        text[k] = (char)(rand() % 256);
        write_file(DIR_NAME "/empty.gpx", text, n);
        gpx_load(DIR_NAME "/empty.gpx", &t);
        text[k] = save;
    }
    track_clear(&t);
    free(text);
    remove(DIR_NAME "/empty.gpx");

    NEED(press("BACK") && kept.screen == LIST && nlist == 2, "BACK does not go to the list");
    shot("list");
    layout L = lay(&fake);
    touch(L.rows.x + 50, L.rows.y + row_h(&fake) * 3 / 2);      /* other.gpx comes first */
    NEED(kept.screen == PAST && kept.name[0] == '2', "a tap opens %s", kept.name);
    CHECK(press("DELETE") && shown("REALLY DELETE?", &b) && press("KM") && shown("DELETE", &b) && press("MILES"), "DELETE does not ask, or is not taken back");
    CHECK(press("DELETE") && press("REALLY DELETE?") && kept.screen == LIST && nlist == 1, "it is not deleted");
    remove(DIR_NAME "/other.gpx");
    CHECK(press("BACK") && press("TRACKS") && !nlist, "the list is not empty");
    press("BACK");
}

static void test_nothing(void)
{
    int had = toasts;
    NEED(press("RECORD") && rec.on, "RECORD does not");
    fix(0, 0, 100, 0);
    NEED(press("STOP") && !rec.on, "STOP does not");
    on_files();
    CHECK(!nlist && toasts == had + 1 && kept.screen == HERE, "a track without a place is kept");
    /* after half a minute a worse place is good enough */
    press("RECORD");
    for (int i = 0; i < 40; i++) fix(0, 0, 40, 0);
    CHECK(rec.way.n == 1, "40 m exact: %d places after 40 s", rec.way.n);
    press("STOP");
    press("DELETE");
    press("REALLY DELETE?");
    press("BACK");
    clock_ns += 60000000000;
    capk_box b;
    CHECK(!shown("MAPS", &b), "a place from a minute ago is shown as if it were now");
}

static void test_sizes(void)
{
    static const int sizes[][6] = { { 720, 1280, 48, 96, 0, 0 }, { 2400, 1080, 60, 60, 120, 0 }, { 1080, 1200, 100, 60, 0, 0 },
                                    { 1600, 2560, 60, 40, 0, 0 }, { 900, 700, 0, 0, 0, 0 } };
    char name[32];
    fix(0, 0, 4, 0);
    press("RECORD");
    for (int i = 0; i < 60; i++) fix(200 * cos(i * 0.1), 90 * sin(i * 0.13), 4, 0);
    for (int i = 0; i < 5; i++) {
        size(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3], sizes[i][4], sizes[i][5]);
        snprintf(name, sizeof name, "here-%dx%d", sizes[i][0], sizes[i][1]);
        shot(name);
    }
    upright();
    press("STOP");
    for (int i = 0; i < 5; i++) {
        size(sizes[i][0], sizes[i][1], sizes[i][2], sizes[i][3], sizes[i][4], sizes[i][5]);
        draw();
    }
    upright();
    no_gps = 1;
    app_init(&fake);
    capk_box b;
    CHECK(!shown("RECORD", &b), "RECORD without a GPS");
}

int main(int argc, char **argv)
{
    if (argc < 4 || chdir(argv[1])) { fprintf(stderr, "usage: track_test DIR SANS BOLD\n"); return 2; }
    font_path[0] = argv[2];
    font_path[1] = argv[3];
    upright();
    test_sums();
    test_walk();
    test_list();
    test_nothing();
    test_sizes();
    track_clear(&past);
    track_clear(&rec.way);
    free(list);
    free(screen.px);
    capk_font_free(sans);
    if (bold != sans) capk_font_free(bold);
    if (fails) { printf("track: %d of %d checks failed\n", fails, checks); return 1; }
    printf("track: all %d checks passed\n", checks);
    return 0;
}
