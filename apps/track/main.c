/* track: records the way you go, by GPS (capk_location_start), also with the screen off and the app
 * closed (capk_location_background), and keeps it as a GPX file in Documents/capk.
 *   HERE   where the phone is, and the track that is being recorded
 *   LIST   the tracks there are
 *   PAST   one of them
 * The track itself and its file are in track.c. */
#include "track.h"
#include "capk.h"
#include "../compass/shapes.h"
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef DOCUMENTS
#define DOCUMENTS "/storage/emulated/0/Documents"       /* an app may write there without a permission */
#endif
#define DIR_NAME DOCUMENTS "/capk"
#define MAY "android.permission.ACCESS_FINE_LOCATION"
#define UNITS "units"

#define WORST 50                        /* m: a place less exact than this says nothing about the way */
#define GOOD 20                         /* the first one should be this exact, */
#define PATIENCE 30                     /* but after so many seconds any will do */
#define STALE 10                        /* s: then a place is not where the phone is now */

enum { HERE, LIST, PAST };
static struct {                         /* survives a restart: see capk_keep */
    int screen;
    float y;                            /* the list, scrolled, in pixels */
    char name[64];                      /* PAST: the file */
} kept;

static capk_app *app;
static capk_font *sans, *bold;
static int32_t miles;
static int gps;                         /* there is one */
static int allowed;
static capk_place now;                  /* the last one; now.ns 0: none yet */
static capk_timer tick;                 /* each second while HERE is on the screen */

static struct {                         /* the recording; it outlives the activity */
    int on, bad;                        /* bad: the file cannot be written */
    int64_t start;                      /* CLOCK_BOOTTIME */
    track way;
    gpx file;
    char name[64], told[32];            /* what the notification says */
} rec;

static track past;                      /* PAST: the track */
static int past_secs, sure;             /* sure: DELETE was pressed once */

typedef struct { char name[64]; double length; int secs; } entry;     /* secs -1: not a file of this app */
static entry *list;
static int nlist;
static capk_scroll scroll;

static int rec_secs(void) { return (int)((capk_boot_ns() - rec.start) / 1000000000); }
static int known(void) { return now.ns && capk_boot_ns() - now.ns < (int64_t)STALE * 1000000000; }

static void path_of(char *path, size_t size, const char *name) { snprintf(path, size, DIR_NAME "/%s", name); }

/* ------------------------------------------------------------------ as text */

static void say_length(char *s, size_t n, double m)
{
    if (miles && m >= 160.9344) snprintf(s, n, "%.2f mi", m / 1609.344);
    else if (miles) snprintf(s, n, "%.0f ft", m / 0.3048);
    else if (m >= 1000) snprintf(s, n, "%.2f km", m / 1000);
    else snprintf(s, n, "%.0f m", m);
}
static void say_speed(char *s, size_t n, double mps)
{
    if (isnan(mps)) snprintf(s, n, "-");
    else snprintf(s, n, miles ? "%.1f mph" : "%.1f km/h", mps * (miles ? 2.236936 : 3.6));
}
static double high(float m) { return (double)m / (miles ? 0.3048 : 1); }
static void say_time(char *s, size_t n, int secs) { snprintf(s, n, "%d:%02d:%02d", secs / 3600, secs / 60 % 60, secs % 60); }

/* "2026-12-19 15-20-05.gpx" is "2026-12-19  15:20"; another file keeps its name */
static void say_name(char *s, size_t n, const char *name)
{
    int y, mo, d, h, mi, sec;
    if (sscanf(name, "%4d-%2d-%2d %2d-%2d-%2d", &y, &mo, &d, &h, &mi, &sec) == 6)
        snprintf(s, n, "%04d-%02d-%02d  %02d:%02d", y, mo, d, h, mi);
    else snprintf(s, n, "%s", name);
}

/* ------------------------------------------------------------------ the files */

static int by_name(const void *a, const void *b) { return strcmp(((const entry *)b)->name, ((const entry *)a)->name); }

/* the newest first */
static void list_files(void)
{
    nlist = 0;
    DIR *d = opendir(DIR_NAME);
    for (struct dirent *e; d && (e = readdir(d)); ) {
        size_t n = strlen(e->d_name);
        char path[512];
        if (n < 5 || n >= sizeof list->name || strcmp(e->d_name + n - 4, ".gpx") || (rec.on && !strcmp(e->d_name, rec.name))) continue;
        if (nlist % 64 == 0) {
            entry *more = realloc(list, (size_t)(nlist + 64) * sizeof *list);
            if (!more) break;
            list = more;
        }
        entry *f = &list[nlist++];
        strcpy(f->name, e->d_name);
        path_of(path, sizeof path, f->name);
        if (gpx_about(path, &f->length, &f->secs)) { f->length = 0; f->secs = -1; }
    }
    if (d) closedir(d);
    if (nlist) qsort(list, (size_t)nlist, sizeof *list, by_name);
    LOGI("track: %d files", nlist);
}

static void show(capk_app *a, int screen)
{
    kept.screen = screen;
    scroll = (capk_scroll){ 0 };
    sure = 0;
    capk_animate(a, 0);
    if (screen == LIST) list_files();
    if (screen != PAST) track_clear(&past);
    capk_redraw(a);
}

static void open_past(capk_app *a, const char *name)
{
    char path[512];
    double length;
    if (name != kept.name) snprintf(kept.name, sizeof kept.name, "%s", name);
    path_of(path, sizeof path, kept.name);
    if (gpx_load(path, &past)) {
        capk_toast(a, "That file could not be read");
        show(a, LIST);
        return;
    }
    if (gpx_about(path, &length, &past_secs)) past_secs = 0;
    LOGI("track: opened, %d places, %.0f m, %d s", past.n, past.length, past_secs);
    show(a, PAST);
}

/* ------------------------------------------------------------------ recording */

static const capk_canvas *notice_icon(void)
{
    static uint32_t px[48 * 48];
    static capk_canvas c = { px, 48, 48, 48 };
    uint32_t on = RGB(255, 255, 255);
    capk_line(&c, 9, 39, 20, 22, 5, on);
    capk_line(&c, 20, 22, 29, 30, 5, on);
    capk_line(&c, 29, 30, 38, 10, 5, on);
    capk_circle(&c, 9, 39, 6, on);
    capk_circle(&c, 38, 10, 8, on);
    capk_circle(&c, 38, 10, 3, 0);
    return &c;
}

/* 0, or -1 if Android does not let it go on in the background */
static int tell(capk_app *a, int again)
{
    char text[32];
    say_length(text, sizeof text, rec.way.length);
    if (!again && !strcmp(text, rec.told)) return 0;
    strcpy(rec.told, text);
    capk_notice n = { .title = "Recording a track", .text = text, .clock = rec.start, .icon = notice_icon() };
    return capk_location_background(a, &n);
}

static void rec_start(capk_app *a)
{
    char path[512];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(rec.name, sizeof rec.name, "%Y-%m-%d %H-%M-%S.gpx", &tm);
    path_of(path, sizeof path, rec.name);
    mkdir(DOCUMENTS, 0775);
    mkdir(DIR_NAME, 0775);
    if (gpx_begin(&rec.file, path)) {
        LOGE("track: cannot make the file");
        capk_toast(a, "No file can be made in Documents/capk");
        return;
    }
    track_clear(&rec.way);
    rec.on = 1;
    rec.bad = 0;
    rec.start = capk_boot_ns();
    if (tell(a, 1)) capk_toast(a, "It records only while the app is open");
    capk_permission(a, "android.permission.POST_NOTIFICATIONS", 1);
    LOGI("track: recording");
}

static void rec_place(capk_app *a, const capk_place *p)
{
    spot s = { p->lat, p->lon, p->altitude };
    track *w = &rec.way;
    if (p->ns < rec.start || !(p->accuracy <= WORST)) return;           /* a NAN is not either */
    if (!w->n ? p->accuracy > GOOD && rec_secs() < PATIENCE : !track_moved(w->p[w->n - 1], s, p->accuracy)) return;
    if (track_add(w, s)) return;
    if (gpx_add(&rec.file, s, p->ms) || gpx_sum(&rec.file, w->length, rec_secs())) {
        if (!rec.bad) LOGE("track: cannot write the file");
        rec.bad = 1;
    }
    tell(a, 0);
    LOGI("track: %d places, %.0f m", w->n, w->length);
}

static void rec_stop(capk_app *a)
{
    char path[512];
    int secs = rec_secs();
    path_of(path, sizeof path, rec.name);
    capk_location_background(a, NULL);
    rec.on = 0;
    if (gpx_sum(&rec.file, rec.way.length, secs)) rec.bad = 1;
    if (gpx_end(&rec.file)) rec.bad = 1;
    LOGI("track: stopped, %d places, %.0f m, %d s", rec.way.n, rec.way.length, secs);
    if (rec.way.n) {
        if (rec.bad) capk_toast(a, "The file could not be written whole");
        capk_media_scan(a, path);
        open_past(a, rec.name);
    } else {
        unlink(path);
        capk_toast(a, "No place was found: nothing to keep");
    }
    track_clear(&rec.way);
}

static void on_place(capk_app *a, const capk_place *p)
{
    if (p) {
        if (!known()) LOGI("track: a place, %.0f m exact", (double)p->accuracy);
        now = *p;
        if (rec.on) rec_place(a, p);
    }
    if (kept.screen == HERE) capk_redraw(a);
}

/* ------------------------------------------------------------------ layout */

#define STATS 4
typedef struct {
    capk_box left, units, theme;        /* left: TRACKS, or BACK */
    capk_box status, map, stats;
    capk_box key, maps, share;          /* RECORD and MAPS (where the phone is, in another app), or DELETE and SHARE */
    capk_box rows;                      /* the list */
} layout;

static int scale(const capk_app *a) { return capk_dp(a, 2); }
static int row_h(const capk_app *a) { return capk_dp(a, 64); }

static layout lay(const capk_app *a)
{
    layout L = { 0 };
    int g = capk_dp(a, 8), s = scale(a), bh = capk_dp(a, 44), kh = capk_dp(a, 56);
    capk_box S = capk_inset(capk_safe(a), g);
    int tw = CAPK_THEME_W * s + g;
    L.theme = (capk_box){ S.x + S.w - tw, S.y, tw, bh };
    capk_box row = { S.x, S.y, S.w - tw - g, bh };
    L.left = capk_cell(row, 0, 2, g);
    L.units = capk_cell(row, 1, 2, g);
    int y = S.y + bh + g, h = S.y + S.h - y, sh = capk_dp(a, 52);
    L.rows = (capk_box){ S.x, y, S.w, a->height - y };
    if (S.w > S.h) {                                /* the map at the left, the rest beside it */
        int w = S.w / 2, x = S.x + w + 2 * g, rw = S.x + S.w - x;
        L.map = (capk_box){ S.x, y, w, h };
        L.status = (capk_box){ x, y, rw, sh };
        L.key = (capk_box){ x, S.y + S.h - kh, rw, kh };
        L.stats = (capk_box){ x, y + sh + g, rw, L.key.y - g - (y + sh + g) };
    } else {
        int all = capk_dp(a, 136);
        if (all > h / 3) all = h / 3;
        L.status = (capk_box){ S.x, y, S.w, sh };
        L.key = (capk_box){ S.x, S.y + S.h - kh, S.w, kh };
        L.stats = (capk_box){ S.x, L.key.y - g - all, S.w, all };
        L.map = (capk_box){ S.x, y + sh + g, S.w, L.stats.y - g - (y + sh + g) };
    }
    if (kept.screen != LIST) {
        capk_box keys = L.key;
        L.key = capk_cell(keys, 0, 2, g);
        L.maps = L.share = capk_cell(keys, 1, 2, g);
    }
    return L;
}

/* ------------------------------------------------------------------ draw */

typedef struct {
    uint32_t bg, face, grid, ink, dim, key, way, start, end, me, about, rec, rec_ink, warn;
} palette;
static const palette light = {
    .bg = RGB(236, 238, 241), .face = RGB(250, 250, 247), .grid = RGB(222, 225, 222), .ink = RGB(32, 38, 46),
    .dim = RGB(104, 112, 124), .key = RGB(212, 217, 224), .way = RGB(32, 112, 200), .start = RGB(46, 150, 84),
    .end = RGB(206, 52, 44), .me = RGB(236, 112, 20), .about = RGB(246, 224, 200), .rec = RGB(196, 44, 40),
    .rec_ink = RGB(255, 255, 255), .warn = RGB(186, 84, 0),
};
static const palette dark = {
    .bg = RGB(16, 19, 24), .face = RGB(25, 30, 36), .grid = RGB(44, 51, 60), .ink = RGB(232, 236, 241),
    .dim = RGB(142, 151, 165), .key = RGB(42, 49, 60), .way = RGB(98, 170, 250), .start = RGB(82, 196, 122),
    .end = RGB(240, 94, 86), .me = RGB(255, 152, 60), .about = RGB(74, 56, 40), .rec = RGB(190, 48, 44),
    .rec_ink = RGB(255, 255, 255), .warn = RGB(255, 170, 74),
};

/* s at x, y, smaller if it would be wider than w; returns the y below it */
static int line(capk_canvas *c, capk_font *f, int x, int y, int w, int px, uint32_t color, const char *s)
{
    int wide = capk_font_width(f, px, s), below = y + capk_font_line(f, px);
    if (wide > w) {
        int smaller = px * w / wide;
        y += capk_font_ascent(f, px) - capk_font_ascent(f, smaller);
        px = smaller;
    }
    capk_font_text(c, f, x, y, px, color, s);
    return below;
}

/* the lines of the grid are so many m apart: a round number of m, km, feet or miles, and `least` or more */
static double grid_of(double least, char *s, size_t n)
{
    double unit = !miles ? (least > 500 ? 1000 : 1) : least > 150 ? 1609.344 : 0.3048;
    double ten = pow(10, floor(log10(least / unit))), k = ten;
    if (k * unit < least) k = 2 * ten;
    if (k * unit < least) k = 5 * ten;
    if (k * unit < least) k = 10 * ten;
    snprintf(s, n, "%g %s", k, unit > 1000 ? "mi" : unit > 999 ? "km" : miles ? "ft" : "m");
    return k * unit;
}

/* the track from above, north up, as large as fits, and where the phone is (or NULL) */
static void draw_map(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const track *t,
                     const spot *me, float accuracy)
{
    capk_rect(c, b.x, b.y, b.w, b.h, p->face);
    if (!t->n && !me) return;
    spot from = t->n ? t->p[0] : *me;
    double x0 = INFINITY, x1 = -INFINITY, y0 = INFINITY, y1 = -INFINITY, x, y;
    for (int i = me ? -1 : 0; i < t->n; i++) {
        track_flat(from, i < 0 ? *me : t->p[i], &x, &y);
        x0 = fmin(x0, x); x1 = fmax(x1, x);
        y0 = fmin(y0, y); y1 = fmax(y1, y);
    }
    int edge = capk_dp(a, 20);
    if (b.w <= 2 * edge || b.h <= 2 * edge) return;
    double px = fmin((b.w - 2 * edge) / fmax(x1 - x0, 80), (b.h - 2 * edge) / fmax(y1 - y0, 80));   /* to a m */
    double left = (double)b.x + b.w / 2.0 - (x0 + x1) / 2 * px, top = (double)b.y + b.h / 2.0 + (y0 + y1) / 2 * px;

    char text[32];
    double step = grid_of(capk_dp(a, 56) / px, text, sizeof text) * px;
    int thin = capk_dp(a, 1), small = capk_dp(a, 13);
    for (double g = left + ceil((b.x - left) / step) * step; g < b.x + b.w - thin; g += step) capk_rect(c, (int)g, b.y, thin, b.h, p->grid);
    for (double g = top + ceil((b.y - top) / step) * step; g < b.y + b.h - thin; g += step) capk_rect(c, b.x, (int)g, b.w, thin, p->grid);

    point at = { 0, 0 };
    float big = (float)capk_dp(a, 7), thick = (float)capk_dp(a, 4);
    if (me) {
        track_flat(from, *me, &x, &y);
        at = (point){ (float)(left + x * px), (float)(top - y * px) };
        float room = fminf(fminf(at.x - (float)b.x, (float)(b.x + b.w) - at.x), fminf(at.y - (float)b.y, (float)(b.y + b.h) - at.y));
        shape_disc(c, at, fminf(accuracy * (float)px, room), p->about);
    }
    point last = { 0, 0 };
    for (int i = 0; i < t->n; i++) {
        track_flat(from, t->p[i], &x, &y);
        point q = { (float)(left + x * px), (float)(top - y * px) };
        if (i && i < t->n - 1 && hypotf(q.x - last.x, q.y - last.y) < 3) continue;
        if (i) shape_line(c, last, q, thick, p->way);
        shape_disc(c, q, thick / 2, p->way);
        last = q;
    }
    if (t->n) {
        track_flat(from, from, &x, &y);
        shape_disc(c, (point){ (float)(left + x * px), (float)(top - y * px) }, big, p->start);
        if (!me) shape_disc(c, last, big, p->end);
    }
    if (me) {
        shape_disc(c, at, big, p->face);
        shape_disc(c, at, big * 0.75f, p->me);
    }
    char grid[48];
    snprintf(grid, sizeof grid, "grid %s", text);
    int m = capk_dp(a, 6);
    capk_font_text(c, sans, b.x + m, b.y + b.h - m - capk_font_line(sans, small), small, p->dim, grid);
    capk_font_text(c, sans, b.x + b.w - m - capk_font_width(sans, small, "north up"), b.y + m, small, p->dim, "north up");
}

/* two by two */
static void draw_stats(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const char *const name[STATS],
                       char value[STATS][40])
{
    int g = capk_dp(a, 8);
    for (int i = 0; i < STATS; i++) {
        capk_box row = { b.x, b.y + i / 2 * (b.h + g) / 2, b.w, (b.h - g) / 2 }, q = capk_cell(row, i % 2, 2, g);
        int small = capk_dp(a, 12), large = capk_dp(a, 28), pad = capk_dp(a, 8);
        int all = capk_font_line(sans, small) + capk_font_line(bold, large);
        if (all > q.h) { small = small * q.h / all; large = large * q.h / all; all = q.h; }
        capk_rect(c, q.x, q.y, q.w, q.h, p->face);
        int y = line(c, sans, q.x + pad, q.y + (q.h - all) / 2, q.w - 2 * pad, small, p->dim, name[i]);
        line(c, bold, q.x + pad, y, q.w - 2 * pad, large, p->ink, value[i]);
        capk_access(c, q, CAPK_TEXT, NULL);
    }
}

static void draw_here(capk_canvas *c, const capk_app *a, const palette *p, const layout *L)
{
    char s[96], value[STATS][40], more[64] = "";
    int seen, used, on = capk_location_status(&seen, &used), here = known() && on == 1;
    uint32_t color = p->ink;
    spot me = { now.lat, now.lon, now.altitude };
    if (!gps) snprintf(s, sizeof s, "This phone has no GPS");
    else if (!allowed) {
        snprintf(s, sizeof s, "It may not know where the phone is");
        snprintf(more, sizeof more, "ALLOW, and then the precise location");
    } else if (on == 0) {
        snprintf(s, sizeof s, "Location is off in the phone's settings");
        color = p->warn;
    } else if (rec.bad) {
        snprintf(s, sizeof s, "The file cannot be written");
        color = p->warn;
    } else if (here) {
        int n = snprintf(s, sizeof s, "\302\261%.0f %s", high(now.accuracy), miles ? "ft" : "m");
        if (used) snprintf(s + n, sizeof s - (size_t)n, ", by %d satellites", used);
        snprintf(more, sizeof more, "%.5f, %.5f", now.lat, now.lon);
    } else {
        snprintf(s, sizeof s, "Looking for the satellites: %d heard", seen);
        snprintf(more, sizeof more, "it can take minutes, and needs an open sky");
    }
    int px = capk_dp(a, 17), small = capk_dp(a, 14);
    int y = line(c, sans, L->status.x, L->status.y, L->status.w, px, color, s);
    line(c, sans, L->status.x, y, L->status.w, small, p->dim, more);

    draw_map(c, a, p, L->map, &rec.way, here ? &me : NULL, now.accuracy);
    static const char *const names[STATS] = { "DISTANCE", "TIME", "SPEED", "ALTITUDE" };
    say_length(value[0], sizeof value[0], rec.way.length);
    say_time(value[1], sizeof value[1], rec.on ? rec_secs() : 0);
    say_speed(value[2], sizeof value[2], here ? (double)now.speed : (double)NAN);
    if (here && !isnan(now.altitude)) snprintf(value[3], sizeof value[3], "%.0f %s", high(now.altitude), miles ? "ft" : "m");
    else strcpy(value[3], "-");
    draw_stats(c, a, p, L->stats, names, value);

    if (!gps) return;
    if (!allowed) capk_button_fit(c, a, L->key, scale(a), p->key, p->ink, "ALLOW");
    else capk_button_fit(c, a, L->key, scale(a), p->rec, p->rec_ink, rec.on ? "STOP" : "RECORD");
    if (here) capk_button_fit(c, a, L->maps, scale(a), p->key, p->ink, "MAPS");
}

static void draw_past(capk_canvas *c, const capk_app *a, const palette *p, const layout *L)
{
    char s[96], value[STATS][40];
    say_name(s, sizeof s, kept.name);
    int y = line(c, bold, L->status.x, L->status.y, L->status.w, capk_dp(a, 17), p->ink, s);
    snprintf(s, sizeof s, "Documents/capk/%s", kept.name);
    line(c, sans, L->status.x, y, L->status.w, capk_dp(a, 14), p->dim, s);
    draw_map(c, a, p, L->map, &past, NULL, 0);
    static const char *const names[STATS] = { "DISTANCE", "TIME", "AVERAGE SPEED", "ALTITUDE" };
    say_length(value[0], sizeof value[0], past.length);
    say_time(value[1], sizeof value[1], past_secs);
    say_speed(value[2], sizeof value[2], past_secs ? past.length / past_secs : (double)NAN);
    if (past.n && !isnan(past.low))
        snprintf(value[3], sizeof value[3], "%.0f to %.0f %s", high(past.low), high(past.high), miles ? "ft" : "m");
    else strcpy(value[3], "-");
    draw_stats(c, a, p, L->stats, names, value);
    capk_button_fit(c, a, L->key, scale(a), sure ? p->rec : p->key, sure ? p->rec_ink : p->ink, sure ? "REALLY DELETE?" : "DELETE");
    capk_button_fit(c, a, L->share, scale(a), p->key, p->ink, "SHARE");
}

static void draw_list(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    int rh = row_h(a), big = capk_dp(a, 18), small = capk_dp(a, 14), pad = capk_dp(a, 8);
    int foot = a->height - capk_bottom(a);              /* the last row can come out from under the system's bar */
    capk_scroll_move(a, &scroll, &kept.y, nlist * rh + foot - L->rows.h);
    if (!nlist) line(c, sans, L->rows.x, L->rows.y, L->rows.w, big, p->dim, "No tracks yet");
    for (int i = (int)(kept.y / (float)rh); i < nlist; i++) {
        int y = L->rows.y + i * rh - (int)kept.y;
        if (y >= a->height) break;
        char s[64], t[24], sum[96];
        capk_rect(c, L->rows.x, y, L->rows.w, rh - capk_dp(a, 2), p->face);
        say_name(s, sizeof s, list[i].name);
        int below = line(c, bold, L->rows.x + pad, y + capk_dp(a, 8), L->rows.w - 2 * pad, big, p->ink, s);
        say_length(s, sizeof s, list[i].length);
        say_time(t, sizeof t, list[i].secs);
        if (list[i].secs < 0) strcpy(sum, "from another app");
        else snprintf(sum, sizeof sum, "%s in %s", s, t);
        line(c, sans, L->rows.x + pad, below, L->rows.w - 2 * pad, small, p->dim, sum);
        capk_access(c, capk_cross((capk_box){ L->rows.x, y, L->rows.w, rh - capk_dp(a, 2) }, L->rows), CAPK_BUTTON, NULL);
    }
    /* over the row that is half scrolled away */
    capk_rect(c, 0, 0, a->width, L->rows.y, p->bg);
    capk_scroll_bar(c, a, kept.y, nlist * rh, L->rows, p->key);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    int s = scale(a);
    capk_clear(c, p->bg);
    if (kept.screen == LIST) draw_list(c, a, p, &L);
    else if (kept.screen == PAST) draw_past(c, a, p, &L);
    else draw_here(c, a, p, &L);
    capk_button_fit(c, a, L.left, s, p->key, p->ink, kept.screen == HERE ? "TRACKS" : "BACK");
    capk_button_fit(c, a, L.units, s, p->key, p->ink, miles ? "MILES" : "KM");
    capk_access_is(0, miles ? "Units: miles" : "Units: kilometers");
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);
}

/* ------------------------------------------------------------------ input */

static void back(capk_app *a) { show(a, kept.screen == LIST ? HERE : LIST); }       /* on HERE, to the list */

static void press_here(capk_app *a, const layout *L, float x, float y)
{
    if (gps && capk_inside(L->key, x, y)) {
        if (!allowed) capk_permission(a, MAY, 1);
        else if (rec.on) rec_stop(a);
        else rec_start(a);
    } else if (known() && capk_inside(L->maps, x, y)) {
        char url[96];
        snprintf(url, sizeof url, "geo:%.6f,%.6f?q=%.6f,%.6f", now.lat, now.lon, now.lat, now.lon);
        if (capk_open_url(a, url)) capk_toast(a, "No app shows maps");
    }
}

static void press_delete(capk_app *a)
{
    char path[512];
    if (!sure) { sure = 1; return; }
    path_of(path, sizeof path, kept.name);
    if (unlink(path)) capk_toast(a, "It could not be deleted");
    else LOGI("track: deleted");
    show(a, LIST);
}

static void press_share(capk_app *a)
{
    char path[512];
    path_of(path, sizeof path, kept.name);
    if (capk_share_file(a, path)) capk_toast(a, "It could not be shared");
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getKeyCode(e) != AKEYCODE_BACK || kept.screen == HERE) return 0;
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) back(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    if (kept.screen == LIST && capk_scroll_input(a, &scroll, &kept.y, e, L.rows, row_h(a))) {
        int i = (int)((y - (float)L.rows.y + kept.y) / (float)row_h(a));
        if (i >= 0 && i < nlist) open_past(a, list[i].name);
        return 1;
    }
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
    int was_sure = sure;
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (capk_inside(L.units, x, y)) {
        miles = !miles;
        capk_save(a, UNITS, &miles, sizeof miles);
        if (rec.on) tell(a, 0);
    } else if (capk_inside(L.left, x, y)) back(a);
    else if (kept.screen == HERE) press_here(a, &L, x, y);
    else if (kept.screen == PAST && capk_inside(L.key, x, y)) press_delete(a);
    else if (kept.screen == PAST && capk_inside(L.share, x, y)) press_share(a);
    if (was_sure) sure = 0;                             /* anything else takes it back */
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ starting */

static void on_tick(void *data)
{
    (void)data;
    if (kept.screen == HERE) capk_redraw(app);          /* the time, and a place that gets old */
    capk_timer_start(&tick, 1000, on_tick, NULL);
}

static void on_life(int resumed)
{
    if (!resumed) { capk_timer_stop(&tick); return; }
    allowed = capk_permission(app, MAY, 0);
    LOGI("track: %s", allowed ? "may know the place" : "no permission to know the place");
    if (rec.on) tell(app, 1);                           /* it may be allowed to show it only now */
    on_tick(NULL);
}

void app_init(capk_app *a)
{
    static int once;
    app = a;
    if (!once) {                        /* once per process; activities come and go */
        once = 1;
        sans = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        if (!capk_load_into(a, UNITS, &miles, sizeof miles)) {
            char country[2];
            AConfiguration_getCountry(a->config, country);
            miles = !memcmp(country, "US", 2);
        }
    }
    gps = !capk_location_start(a, 1000, on_place);
    if (!gps) LOGI("track: no GPS");
    capk_on_lifecycle(on_life);
    if (!capk_keep(a, &kept, sizeof kept) || kept.screen < HERE || kept.screen > PAST || rec.on) memset(&kept, 0, sizeof kept);
    kept.name[sizeof kept.name - 1] = 0;
    if (kept.screen == PAST) open_past(a, kept.name);
    else if (kept.screen == LIST) list_files();
}
