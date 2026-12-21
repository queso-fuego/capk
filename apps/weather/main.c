/* weather: what it is like in a place, the next hours and the week, from Open-Meteo (forecast.c).
 *   NOW      the place's weather
 *   PLACES   those that were picked; a search for others; and HERE, where the phone is
 * The home screen's widget shows the last place. Android fetches its news every hour (capk_job), also when the
 * app is closed. */
#include "forecast.h"
#include "sky.h"
#include "capk.h"
#include "../compass/shapes.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MAY "android.permission.ACCESS_COARSE_LOCATION"
enum { MOST = 12, FOUND = 20, OLD = 15 * 60, EVERY = 60 };      /* OLD: s, a forecast is fetched anew; EVERY: min, for the widget */

static struct {                         /* a file */
    int version, n, at, fahrenheit;     /* at: the one that is shown */
    place p[MOST];
} mine;
static struct { int version; forecast f; } last;                /* another: the last one that came, of mine.p[mine.at] or of no use */
#define VERSION 1

static capk_app *app;
static capk_font *sans, *bold;
static int places, widgets = 1;         /* places: the screen; widgets: there is one, so there is no button for it */
static capk_scroll scroll;
static float now_y, list_y;
static capk_timer tick;

static int asking, in_job;              /* a forecast is on its way: asking counts the requests, to know the last one */
static char trouble[80];                /* why there is none */
static int locating;                    /* 1: the permission was asked for, 2: the place */

static char typed[64];                  /* the search */
static place found[FOUND];
static int nfound = -1, searching;      /* nfound -1: nothing was searched for */
static char said[80];                   /* what came of it */

static place *here(void) { return mine.n ? &mine.p[mine.at] : NULL; }
/* the forecast of the place that is shown, or NULL */
static const forecast *known(void)
{
    const place *p = here();
    return p && last.version == VERSION && fabs(last.f.lat - p->lat) < 0.005 && fabs(last.f.lon - p->lon) < 0.005 ? &last.f : NULL;
}
static void save_mine(capk_app *a) { mine.version = VERSION; capk_save(a, "places", &mine, sizeof mine); }

/* ------------------------------------------------------------------ the forecast */

static void job_done(capk_app *a) { if (in_job) { in_job = 0; capk_job_done(a); } }

static void on_forecast(capk_app *a, void *user, const capk_http_response *r)
{
    if ((int)(intptr_t)user != asking) {                        /* another place was picked meanwhile */
        if (!asking) job_done(a);
        return;
    }
    asking = 0;
    const place *p = here();
    static forecast f;
    f = (forecast){ .lat = p ? p->lat : 0, .lon = p ? p->lon : 0, .fetched = time(NULL) };
    if (r->error) snprintf(trouble, sizeof trouble, "No connection");
    else if (r->status == 429) snprintf(trouble, sizeof trouble, "Asked too often: try again later");
    else if (r->status != 200 || forecast_read(&f, r->body, r->size)) snprintf(trouble, sizeof trouble, "The service has no answer (%d)", r->status);
    else {
        trouble[0] = 0;
        last.version = VERSION;
        last.f = f;
        capk_save(a, "forecast", &last, sizeof last);
        LOGI("weather: %d hours, %d days", f.nhours, f.ndays);
        capk_widget_update(a);
    }
    if (trouble[0]) LOGI("weather: none: %s", trouble);
    job_done(a);
    capk_redraw(a);
}

static void fetch(capk_app *a)
{
    static int count;
    const place *p = here();
    if (!p) { job_done(a); return; }
    char url[640];
    forecast_url(url, sizeof url, p->lat, p->lon);
    asking = ++count;
    if (capk_http_get(a, url, on_forecast, (void *)(intptr_t)asking)) {
        asking = 0;
        snprintf(trouble, sizeof trouble, "It cannot be asked for");
        job_done(a);
    }
}
static void fetch_if_old(capk_app *a)
{
    const forecast *f = known();
    if (here() && !asking && (!f || time(NULL) - f->fetched > OLD || time(NULL) < f->fetched)) fetch(a);
}

/* Android has time for it: capk_job */
static void on_job(capk_app *a)
{
    in_job = 1;
    if (!capk_widget_count(a)) { capk_job(a, 0, on_job); job_done(a); }          /* the user took it away */
    else if (!asking) fetch(a);
}

/* ------------------------------------------------------------------ the places */

static void show(capk_app *a, int list)
{
    places = list;
    scroll = (capk_scroll){ 0 };
    now_y = list_y = 0;
    capk_animate(a, 0);
    if (!list && a->keyboard_up) capk_keyboard(a, 0, NULL);
    capk_redraw(a);
}

static void pick(capk_app *a, const place *q)
{
    place p = *q;                       /* it may be one of mine, which move */
    int i = 0;
    while (i < mine.n && !(p.here ? mine.p[i].here : !mine.p[i].here && fabs(mine.p[i].lat - p.lat) < 0.005 && fabs(mine.p[i].lon - p.lon) < 0.005)) i++;
    if (i == mine.n) {
        if (mine.n == MOST) { memmove(mine.p, mine.p + 1, (MOST - 1) * sizeof *mine.p); i--; }
        else mine.n++;
    }
    mine.p[i] = p;
    mine.at = i;
    save_mine(a);
    trouble[0] = typed[0] = said[0] = 0;
    nfound = -1;
    asking = 0;
    if (!known()) capk_widget_update(a);
    fetch_if_old(a);
    show(a, 0);
}

static void forget(capk_app *a, int i)
{
    if (i < 0 || i >= mine.n) return;
    memmove(&mine.p[i], &mine.p[i + 1], (size_t)(--mine.n - i) * sizeof *mine.p);
    memset(&mine.p[mine.n], 0, sizeof *mine.p);
    int was = mine.at;
    if (mine.at > i || mine.at >= mine.n) mine.at = mine.at ? mine.at - 1 : 0;
    save_mine(a);
    if (was == i) { asking = 0; trouble[0] = 0; fetch_if_old(a); capk_widget_update(a); }
}

static void on_place(capk_app *a, const capk_place *p)
{
    locating = 0;
    if (!p) snprintf(said, sizeof said, "The phone cannot tell where it is");
    else {
        /* on two decimals already here, so that no file has more */
        place q = { .name = "Here", .lat = round(p->lat * 100) / 100, .lon = round(p->lon * 100) / 100, .here = 1 };
        snprintf(q.region, sizeof q.region, "Where the phone was last");
        pick(a, &q);
    }
    capk_redraw(a);
}
static void locate(capk_app *a)
{
    said[0] = 0;
    if (!capk_permission(a, MAY, locating != 1)) {              /* asked once; the answer comes with the next resume */
        if (locating == 1) { locating = 0; snprintf(said, sizeof said, "It may not know where the phone is"); }
        else locating = 1;
        return;
    }
    locating = 2;
    if (!capk_location_once(a, on_place)) return;
    locating = 0;
    snprintf(said, sizeof said, "Location is off in the phone's settings");
}

static void on_found(capk_app *a, void *user, const capk_http_response *r)
{
    if ((int)(intptr_t)user != searching) return;
    searching = 0;
    nfound = r->status == 200 ? places_read(found, FOUND, r->body, r->size) : -1;
    said[0] = 0;
    if (r->error) snprintf(said, sizeof said, "No connection");
    else if (nfound < 0) snprintf(said, sizeof said, "The service has no answer (%d)", r->status);
    else if (!nfound) snprintf(said, sizeof said, "No place of that name");
    LOGI("weather: %d places", nfound);
    list_y = 0;
    capk_redraw(a);
}
static void search(capk_app *a)
{
    static int count;
    char url[400];
    size_t n = strlen(typed);
    while (n && typed[n - 1] == ' ') typed[--n] = 0;            /* keyboards put one after a word */
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    if (n < 2) { snprintf(said, sizeof said, "Type at least two letters"); return; }
    places_url(url, sizeof url, typed);
    searching = ++count;
    said[0] = 0;
    if (capk_http_get(a, url, on_found, (void *)(intptr_t)searching)) { searching = 0; snprintf(said, sizeof said, "It cannot be asked for"); }
    capk_redraw(a);
}

/* ------------------------------------------------------------------ as text */

static int degrees(float c) { return (int)lroundf(mine.fahrenheit ? c * 1.8f + 32 : c); }
static void say_temp(char *s, size_t n, float c)
{
    if (isnan(c)) snprintf(s, n, "-");
    else snprintf(s, n, "%d\302\260", degrees(c));
}
static void say_clock(char *s, size_t n, const forecast *f, int64_t t, const char *how)       /* as the clocks there */
{
    time_t at = (time_t)(t + f->offset);
    struct tm tm;
    gmtime_r(&at, &tm);
    if (!t || !strftime(s, n, how, &tm)) snprintf(s, n, "-");
}

/* ------------------------------------------------------------------ layout */

typedef struct {
    capk_box left, units, theme;        /* PLACES, or BACK; w 0: none */
    capk_box head, view;                /* the place's name; what scrolls */
    capk_box refresh, widget;           /* widget w 0: none */
    capk_box field, go, here, rows;     /* PLACES */
    int wide;
} layout;

static int scale(const capk_app *a) { return capk_dp(a, 2); }
static int row_h(const capk_app *a) { return capk_dp(a, 62); }

static layout lay(const capk_app *a)
{
    layout L = { 0 };
    int g = capk_dp(a, 8), s = scale(a), bh = capk_dp(a, 44), kh = capk_dp(a, 52);
    capk_box S = capk_inset(capk_safe(a), g);
    int tw = CAPK_THEME_W * s + g;
    L.theme = (capk_box){ S.x + S.w - tw, S.y, tw, bh };
    capk_box row = { S.x, S.y, S.w - tw - g, bh };
    L.left = capk_cell(row, 0, 2, g);
    L.units = capk_cell(row, 1, 2, g);
    if (places && nfound < 0 && !here()) { L.left.w = 0; L.units = row; }        /* nowhere to go back to */
    int y = S.y + bh + g, end = S.y + S.h;
    L.wide = S.w > S.h;
    if (places) {
        int low = capk_bottom(a) - g, gw = capk_dp(a, 92);
        L.field = (capk_box){ S.x, y, S.w - 2 * (gw + g), kh };
        L.go = (capk_box){ L.field.x + L.field.w + g, y, gw, kh };
        L.here = (capk_box){ L.go.x + gw + g, y, gw, kh };
        y += kh + g + capk_dp(a, 22);
        L.rows = (capk_box){ S.x, y, S.w, (low < end ? low : end) - y };
        if (L.rows.h < 0) L.rows.h = 0;
        return L;
    }
    L.head = (capk_box){ S.x, y, S.w, capk_dp(a, 48) };
    capk_box keys = { S.x, end - kh, S.w, kh };
    L.refresh = widgets ? keys : capk_cell(keys, 0, 2, g);
    if (!widgets) L.widget = capk_cell(keys, 1, 2, g);
    y += L.head.h + g;
    L.view = (capk_box){ S.x, y, S.w, keys.y - g - y };
    if (L.view.h < 0) L.view.h = 0;
    return L;
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bg, face, grid, ink, dim, key, go, go_ink, warm, wet, warn; } palette;
static const palette light = {
    .bg = RGB(228, 236, 244), .face = RGB(248, 251, 253), .grid = RGB(218, 226, 234), .ink = RGB(24, 34, 48),
    .dim = RGB(92, 106, 124), .key = RGB(203, 215, 228), .go = RGB(22, 98, 178), .go_ink = RGB(255, 255, 255),
    .warm = RGB(226, 112, 36), .wet = RGB(120, 178, 236), .warn = RGB(178, 78, 0),
};
static const palette dark = {
    .bg = RGB(13, 18, 27), .face = RGB(23, 30, 42), .grid = RGB(42, 51, 66), .ink = RGB(233, 238, 245),
    .dim = RGB(143, 156, 176), .key = RGB(39, 50, 67), .go = RGB(30, 104, 186), .go_ink = RGB(255, 255, 255),
    .warm = RGB(255, 160, 84), .wet = RGB(52, 108, 170), .warn = RGB(255, 170, 74),
};

static int line(capk_canvas *c, capk_font *f, int x, int y, int w, int px, uint32_t color, const char *s)
{
    capk_font_cut(c, f, x, y, w, px, color, s);
    return y + capk_font_line(f, px);
}
static void middle(capk_canvas *c, capk_font *f, int x, int y, int px, uint32_t color, const char *s)
{
    capk_font_text(c, f, x - capk_font_width(f, px, s) / 2, y, px, color, s);
}

/* now: the picture, how warm, and what it is called */
static void draw_now(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const forecast *f)
{
    float temp = NAN;
    int code = -1, is_day = 1, pad = capk_dp(a, 10), side = b.h - 2 * pad;
    char s[64], t[32], low[16], high[16];
    capk_rect(c, b.x, b.y, b.w, b.h, p->face);
    forecast_at(f, time(NULL), &temp, &code, &is_day);
    if (side > b.w / 3) side = b.w / 3;
    sky_draw(c, (capk_box){ b.x + pad, b.y + (b.h - side) / 2, side, side }, code, is_day, p->face, a->dark);
    int x = b.x + 2 * pad + side, w = b.x + b.w - pad - x, big = capk_dp(a, 56), px = capk_dp(a, 18), small = capk_dp(a, 14);
    int y = b.y + (b.h - capk_font_line(bold, big) - capk_font_line(bold, px) - capk_font_line(sans, small)) / 2;
    say_temp(t, sizeof t, temp);
    y = line(c, bold, x, y, w, big, p->ink, t);
    y = line(c, bold, x, y, w, px, p->ink, forecast_words(code));
    int d = forecast_day(f, time(NULL));
    s[0] = 0;
    if (d >= 0) {
        say_temp(low, sizeof low, f->days[d].low);
        say_temp(high, sizeof high, f->days[d].high);
        snprintf(s, sizeof s, "%s to %s today", low, high);
    }
    line(c, sans, x, y, w, small, p->dim, s);
    capk_access(c, b, CAPK_TEXT, NULL);
}

enum { FACTS = 6 };
static void draw_facts(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const forecast *f)
{
    static const char *const names[FACTS] = { "FEELS LIKE", "WIND", "HUMIDITY", "UV TODAY", "SUNRISE", "SUNSET" };
    char v[FACTS][32];
    int g = capk_dp(a, 2), d = forecast_day(f, time(NULL)), pad = capk_dp(a, 10), small = capk_dp(a, 12), px = capk_dp(a, 18);
    int old = time(NULL) - f->t > 5400;                         /* then these are not known any more */
    const day *today = d >= 0 ? &f->days[d] : NULL;
    for (int i = 0; i < FACTS; i++) strcpy(v[i], "-");
    if (!old) {
        say_temp(v[0], sizeof v[0], f->feels);
        if (!isnan(f->wind)) snprintf(v[1], sizeof v[1], "%.0f %s %s", (double)f->wind * (mine.fahrenheit ? 0.6213712 : 1), mine.fahrenheit ? "mph" : "km/h", wind_name(f->from));
        if (!isnan(f->humid)) snprintf(v[2], sizeof v[2], "%.0f%%", (double)f->humid);
    }
    if (today && !isnan(today->uv)) snprintf(v[3], sizeof v[3], "%.0f %s", (double)today->uv, today->uv < 2.5f ? "low" : today->uv < 5.5f ? "medium" : today->uv < 7.5f ? "high" : "very high");
    if (today) { say_clock(v[4], sizeof v[4], f, today->rise, "%H:%M"); say_clock(v[5], sizeof v[5], f, today->set, "%H:%M"); }
    for (int i = 0; i < FACTS; i++) {
        capk_box row = { b.x, b.y + i / 3 * (b.h + g) / 2, b.w, (b.h - g) / 2 }, q = capk_cell(row, i % 3, 3, g);
        capk_rect(c, q.x, q.y, q.w, q.h, p->face);
        int y = q.y + (q.h - capk_font_line(sans, small) - capk_font_line(bold, px)) / 2;
        y = line(c, sans, q.x + pad, y, q.w - pad, small, p->dim, names[i]);
        int fit = capk_font_width(bold, px, v[i]) > q.w - pad - g ? px * (q.w - pad - g) / capk_font_width(bold, px, v[i]) : px;
        line(c, bold, q.x + pad, y + (px - fit), q.w - pad, fit, p->ink, v[i]);
        capk_access(c, q, CAPK_TEXT, NULL);
    }
}

/* the next 24 hours: how warm as a line, the chance of rain as bars under it */
enum { AHEAD = 24 };
static void draw_hours(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const forecast *f)
{
    int first = forecast_hour(f, time(NULL)), n = first < 0 ? 0 : f->nhours - first, small = capk_dp(a, 13), pad = capk_dp(a, 8);
    capk_rect(c, b.x, b.y, b.w, b.h, p->face);
    if (n > AHEAD) n = AHEAD;
    if (n < 2) { capk_font_text(c, sans, b.x + pad, b.y + pad, small, p->dim, "The next hours are not known"); return; }
    const hour *h = f->hours + first;
    float low = INFINITY, high = -INFINITY, most = 0;
    for (int i = 0; i < n; i++) {
        if (h[i].temp < low) low = h[i].temp;
        if (h[i].temp > high) high = h[i].temp;
        if (h[i].chance > most) most = h[i].chance;
    }
    if (!(high - low >= 4)) { float m = (high + low) / 2; low = m - 2; high = m + 2; }
    int lh = capk_font_line(sans, small), step = b.w / n < capk_dp(a, 24) ? 4 : 2, icon = capk_dp(a, 30);
    if (b.w / n * step < capk_dp(a, 40)) step = 4;
    /* from the top: the pictures, the line with its numbers, the hours; the bars end above these */
    int foot = b.y + b.h - pad / 2 - lh, top = b.y + pad / 2 + icon + lh + pad / 2, room = foot - pad - top;
    float w = (float)b.w / (float)n;
    for (int i = 0; i < n; i++) {
        if (!(h[i].chance >= 5)) continue;
        int bh = (int)(h[i].chance / 100 * (float)(foot - b.y - icon - pad)), x0 = b.x + (int)((float)i * w), x1 = b.x + (int)((float)(i + 1) * w);
        capk_rect(c, x0, foot - bh, x1 - x0 - 1, bh, p->wet);
    }
#define Y(t) ((float)top + (high - (t)) / (high - low) * (float)room)
    point was = { 0, 0 };
    for (int i = 0; i < n; i++) {
        point q = { (float)b.x + ((float)i + 0.5f) * w, Y(h[i].temp) };
        if (isnan(q.y)) { was.x = 0; continue; }
        if (was.x > 0) shape_line(c, was, q, (float)capk_dp(a, 3), p->warm);
        was = q;
    }
    char label[600], s[32], t[16];
    int k = snprintf(label, sizeof label, "The next hours: ");
    for (int i = step / 2; i < n; i += step) {
        int x = b.x + (int)(((float)i + 0.5f) * w);
        sky_draw(c, (capk_box){ x - icon / 2, b.y + pad / 2, icon, icon }, h[i].code, h[i].day, p->face, a->dark);
        say_temp(t, sizeof t, h[i].temp);
        if (!isnan(h[i].temp)) middle(c, bold, x, (int)Y(h[i].temp) - lh - capk_dp(a, 2), small, p->ink, t);
        say_clock(s, sizeof s, f, h[i].t, "%H");
        middle(c, sans, x, foot, small, p->dim, s);
        if (k < (int)sizeof label - 80)
            k += snprintf(label + k, sizeof label - (size_t)k, "%s%s:00 %s, %s", i > step / 2 ? "; " : "", s, t, forecast_words(h[i].code));
    }
#undef Y
    capk_access(c, b, CAPK_TEXT, label);
}

static int day_h(const capk_app *a) { return capk_dp(a, 44); }
/* a row for each day: its name, the picture, the chance of rain, and from how cold to how warm */
static void draw_days(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const forecast *f)
{
    int first = forecast_day(f, time(NULL)), px = capk_dp(a, 16), small = capk_dp(a, 13), pad = capk_dp(a, 10), rh = day_h(a);
    float low = INFINITY, high = -INFINITY;
    if (first < 0) { line(c, sans, b.x + pad, b.y + pad, b.w, px, p->dim, "The next days are not known"); return; }
    for (int i = first; i < f->ndays; i++) {
        if (f->days[i].low < low) low = f->days[i].low;
        if (f->days[i].high > high) high = f->days[i].high;
    }
    if (!(high - low > 1)) high = low + 1;
    int nw = capk_dp(a, 60), icon = capk_dp(a, 34), cw = capk_dp(a, 44), tw = capk_dp(a, 40);
    for (int i = first; i < f->ndays; i++) {
        const day *d = &f->days[i];
        int y = b.y + (i - first) * rh, ty = y + (rh - 2 - capk_font_line(sans, px)) / 2, x = b.x + pad;
        char s[40], t[16], u[16], rain[24] = "", label[160];
        capk_rect(c, b.x, y, b.w, rh - capk_dp(a, 2), p->face);
        say_clock(s, sizeof s, f, d->t + 43200, "%a");
        line(c, bold, x, ty, nw, px, p->ink, i == first ? "Today" : s);
        x += nw;
        sky_draw(c, (capk_box){ x, y + (rh - capk_dp(a, 2) - icon) / 2, icon, icon }, d->code, 1, p->face, a->dark);
        x += icon + capk_dp(a, 4);
        if (d->chance >= 5) snprintf(rain, sizeof rain, "%.0f%%", (double)d->chance);
        capk_font_text(c, sans, x, ty + (px - small), small, p->dim, rain);
        x += cw;
        say_temp(t, sizeof t, d->low);
        say_temp(u, sizeof u, d->high);
        capk_font_text(c, sans, x + tw - capk_dp(a, 6) - capk_font_width(sans, px, t), ty, px, p->dim, t);
        x += tw;
        int bar = b.x + b.w - pad - tw - x, thick = capk_dp(a, 6), by = y + (rh - capk_dp(a, 2) - thick) / 2;
        if (bar > thick && !isnan(d->low) && !isnan(d->high)) {
            int x0 = x + (int)((d->low - low) / (high - low) * (float)(bar - thick)), x1 = x + thick + (int)((d->high - low) / (high - low) * (float)(bar - thick));
            capk_rect(c, x, by, bar, thick, p->grid);
            capk_rect(c, x0, by, x1 - x0, thick, p->warm);
        }
        capk_font_text(c, bold, b.x + b.w - pad - capk_font_width(bold, px, u), ty, px, p->ink, u);
        say_clock(s, sizeof s, f, d->t + 43200, "%A");
        snprintf(label, sizeof label, "%s: %s, %s to %s%s%s", i == first ? "Today" : s, forecast_words(d->code), t, u, *rain ? ", chance of rain " : "", rain);
        capk_access(c, (capk_box){ b.x, y, b.w, rh - capk_dp(a, 2) }, CAPK_TEXT, label);
    }
}

/* where the parts are in what scrolls, and how high all of it is */
typedef struct { capk_box now, facts, hours, days, by; int all; } parts;
static parts parts_of(const capk_app *a, const layout *L)
{
    parts q;
    int g = capk_dp(a, 8), w = L->view.w, x = L->view.x, nh = capk_dp(a, 124), fh = capk_dp(a, 116), hh = capk_dp(a, 170), dh = DAYS * day_h(a), bh = capk_dp(a, 40);
    if (L->wide) {                      /* the hours and the days at the right */
        int lw = (w - g) * 9 / 20, rx = x + lw + g, rw = w - lw - g;
        q.now = (capk_box){ x, 0, lw, nh };
        q.facts = (capk_box){ x, nh + g, lw, fh };
        q.by = (capk_box){ x, q.facts.y + fh + g, lw, bh };
        q.hours = (capk_box){ rx, 0, rw, hh };
        q.days = (capk_box){ rx, hh + g, rw, dh };
        q.all = q.days.y + dh;
    } else {
        q.now = (capk_box){ x, 0, w, nh };
        q.hours = (capk_box){ x, nh + g, w, hh };
        q.days = (capk_box){ x, q.hours.y + hh + g, w, dh };
        q.facts = (capk_box){ x, q.days.y + dh + g - 0, w, fh };
        q.by = (capk_box){ x, q.facts.y + fh, w, bh };
        q.all = q.by.y + bh;
    }
    return q;
}
static capk_box down(capk_box b, int y) { b.y -= y; return b; }

static void draw_weather(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    const place *q = here();
    const forecast *f = known();
    char s[128] = "", t[48];
    int64_t age = f ? (time(NULL) - f->fetched) / 60 : 0;
    if (f) {
        say_clock(t, sizeof t, f, time(NULL), "%A %H:%M");
        snprintf(s, sizeof s, age < 1 ? "%s, just fetched" : age < 120 ? "%s, fetched %d min ago" : "%s, fetched %d h ago", t, (int)(age < 120 ? age : age / 60));
    }
    if (asking) snprintf(s, sizeof s, "Fetching...");
    else if (trouble[0]) snprintf(s, sizeof s, "%s%s", trouble, f ? ": this is an older one" : "");
    int y = line(c, bold, L->head.x, L->head.y, L->head.w, capk_dp(a, 21), p->ink, q ? q->name : "Weather");
    line(c, sans, L->head.x, y, L->head.w, capk_dp(a, 14), trouble[0] && !asking ? p->warn : p->dim, s);

    if (f) {
        parts r = parts_of(a, L);
        capk_scroll_move(a, &scroll, &now_y, r.all - L->view.h);
        capk_canvas in = *c;                                    /* so that what is half out of it is cut there */
        in.px += (size_t)L->view.y * (size_t)c->stride;
        in.h = L->view.h;
        int d = (int)now_y;
        draw_now(&in, a, p, down(r.now, d), f);
        draw_hours(&in, a, p, down(r.hours, d), f);
        draw_days(&in, a, p, down(r.days, d), f);
        draw_facts(&in, a, p, down(r.facts, d), f);
        capk_box by = down(r.by, d);
        line(&in, sans, by.x + capk_dp(a, 4), by.y + capk_dp(a, 12), by.w, capk_dp(a, 13), p->dim, "Weather data by Open-Meteo.com");
        capk_access(&in, by, CAPK_BUTTON, NULL);
        capk_scroll_bar(c, a, now_y, r.all, L->view, p->key);
    } else if (!asking) {
        line(c, sans, L->view.x, L->view.y, L->view.w, capk_dp(a, 17), p->dim, trouble[0] ? "REFRESH tries again" : "");
    }
    capk_button_fit(c, a, L->refresh, scale(a), p->key, p->ink, "REFRESH");
    if (L->widget.w) {
        capk_button_fit(c, a, L->widget, scale(a), p->key, p->ink, "ADD WIDGET");
        capk_access_is(0, "Add a widget to the home screen");
    }
}

static capk_box field_box(capk_app *a) { return capk_inset(lay(a).field, capk_dp(a, 8)); }
static capk_edit edit = { .text = typed, .size = sizeof typed, .box = field_box, .enter = search };

static int rows(void) { return nfound > 0 ? nfound : nfound < 0 ? mine.n : 0; }
static capk_box bin_of(const capk_app *a, capk_box row)
{
    int w = capk_dp(a, 44), m = capk_dp(a, 8);
    return (capk_box){ row.x + row.w - w - m, row.y + (row.h - w) / 2, w, w };
}

static void draw_places(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    int rh = row_h(a), pad = capk_dp(a, 10), px = capk_dp(a, 17), small = capk_dp(a, 13), n = rows();
    capk_rect(c, L->field.x, L->field.y, L->field.w, L->field.h, p->face);
    edit.font = sans;
    edit.px = capk_dp(a, 18);
    capk_edit_draw(a, c, &edit, p->ink, p->go, a->keyboard_up);
    if (!typed[0]) {
        capk_box b = field_box(a);
        capk_font_cut(c, sans, b.x + capk_dp(a, 3), b.y + (b.h - capk_font_line(sans, edit.px)) / 2, b.w, edit.px, p->dim, "A town");
    }
    capk_button_fit(c, a, L->go, scale(a), p->go, p->go_ink, searching ? "..." : "SEARCH");
    capk_button_fit(c, a, L->here, scale(a), p->key, p->ink, locating == 2 ? "..." : "HERE");
    capk_access_is(0, "Where the phone is, about");
    const char *s = said[0] ? said : locating == 2 ? "Looking where the phone is..." : nfound > 0 ? "Pick one" : mine.n ? "Your places" : "Search for a town, or press HERE to use your area";
    line(c, sans, L->rows.x, L->rows.y - capk_dp(a, 24), L->rows.w, capk_dp(a, 14), said[0] ? p->warn : p->dim, s);

    capk_scroll_move(a, &scroll, &list_y, n * rh - L->rows.h);
    capk_canvas in = *c;
    in.px += (size_t)L->rows.y * (size_t)c->stride;
    in.h = L->rows.h;
    for (int i = (int)(list_y / (float)rh); i < n; i++) {
        const place *q = nfound > 0 ? &found[i] : &mine.p[i];
        capk_box r = { L->rows.x, i * rh - (int)list_y, L->rows.w, rh - capk_dp(a, 2) }, bin = bin_of(a, r);
        if (r.y >= in.h) break;
        capk_rect(&in, r.x, r.y, r.w, r.h, p->face);
        int w = nfound > 0 ? r.w - 2 * pad : bin.x - r.x - 2 * pad;
        int y = line(&in, bold, r.x + pad, r.y + capk_dp(a, 8), w, px, nfound < 0 && i == mine.at ? p->go : p->ink, q->name);
        line(&in, sans, r.x + pad, y, w, small, p->dim, q->region);
        capk_access(&in, (capk_box){ r.x, r.y, nfound > 0 ? r.w : bin.x - r.x, r.h }, CAPK_BUTTON, NULL);
        if (nfound < 0 && bin.y >= 0 && bin.y + bin.h <= in.h) {
            char label[96];
            bin.y += L->rows.y;
            capk_button_fit(c, a, bin, scale(a), p->key, p->ink, "X");
            snprintf(label, sizeof label, "Forget %s", q->name);
            capk_access_is(0, label);
        }
    }
    capk_scroll_bar(c, a, list_y, n * rh, L->rows, p->key);
    capk_edit_over(a, c, &edit, p->go);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    int s = scale(a);
    capk_clear(c, p->bg);
    if (L.left.w) capk_button_fit(c, a, L.left, s, p->key, p->ink, places ? "BACK" : "PLACES");
    capk_button_fit(c, a, L.units, s, p->key, p->ink, mine.fahrenheit ? "F, MPH" : "C, KM/H");
    capk_access_is(0, mine.fahrenheit ? "Units: Fahrenheit and miles" : "Units: Celsius and kilometers");
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);
    if (places) draw_places(c, a, p, &L);
    else draw_weather(c, a, p, &L);
}

/* ------------------------------------------------------------------ the home screen widget */

/* the place and how warm it is; and the next hours, if it is high enough */
static void draw_widget(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    const forecast *f = known();
    const place *q = here();
    int pad = capk_dp(a, 12), small = capk_dp(a, 13), px = capk_dp(a, 15);
    float temp;
    int code, is_day, x = pad, w = c->w - 2 * pad;
    char s[96], t[32];
    capk_job(a, EVERY, on_job);                                 /* there is a widget, so there has to be news */
    capk_clear(c, p->face);
    if (!q || !f || !forecast_at(f, time(NULL), &temp, &code, &is_day)) {
        int y = line(c, bold, x, pad, w, px, p->ink, q ? q->name : "Weather");
        line(c, sans, x, y, w, small, p->dim, q ? "No forecast yet" : "Tap to pick a place");
        return;
    }
    int strip = c->h >= capk_dp(a, 118), top = strip ? c->h - capk_dp(a, 66) : c->h, room = top - pad, big = capk_dp(a, 40);
#define LINES (capk_font_line(bold, px) + capk_font_line(bold, big) * 5 / 6)        /* the name and how warm; the words go under them */
    int under = room >= LINES + capk_font_line(sans, small), full = LINES + (under ? capk_font_line(sans, small) : 0);
    int more = room * 100 / full;                               /* %: all of it larger, where there is room */
    if (more > 170) more = 170;
    if (more > 115 && w > capk_dp(a, 190)) {
        big = big * more / 115;
        px = px * more / 115;
        small = small * (more + 100) / 215;
        full = LINES + capk_font_line(sans, small);
    }
    int side = room < w * 2 / 5 ? room : w * 2 / 5;
    if (side > capk_dp(a, 120)) side = capk_dp(a, 120);
    sky_draw(c, (capk_box){ c->w - pad - side, (top - side) / 2 + (strip ? pad / 3 : 0), side, side }, code, is_day, p->face, a->dark);
    w -= side + pad / 2;
    int d = forecast_day(f, time(NULL)), y = (top - full) / 2 + (strip ? pad / 3 : 0);
    y = line(c, bold, x, y, w, px, p->ink, q->name);
    say_temp(t, sizeof t, temp);
    capk_font_text(c, bold, x, y - big / 12, big, p->ink, t);
    y += capk_font_line(bold, big) * 5 / 6;
    if (d >= 0) {
        char low[16], high[16];
        say_temp(low, sizeof low, f->days[d].low);
        say_temp(high, sizeof high, f->days[d].high);
        snprintf(s, sizeof s, "%s, %s to %s", forecast_words(code), low, high);
    }
    if (d < 0 || capk_font_width(sans, small, s) > w) snprintf(s, sizeof s, "%s", forecast_words(code));
    int wide = capk_font_width(sans, small, s), fit = wide > w ? small * w / wide : small;
    if (fit < capk_dp(a, 10)) fit = capk_dp(a, 10);
    if (under) line(c, sans, x, y, w, fit, p->dim, s);
    if (!strip) return;
    int first = forecast_hour(f, time(NULL)), n = (c->w - pad) / capk_dp(a, 48);
    if (first < 0 || n < 1) return;
    if (n > 8) n = 8;
    for (int i = 0; i < n; i++) {
        int k = first + 1 + i * (n < 5 ? 3 : 2), cx = pad / 2 + (c->w - pad) * (2 * i + 1) / (2 * n), icon = capk_dp(a, 28);
        if (k >= f->nhours) break;
        say_clock(s, sizeof s, f, f->hours[k].t, "%H");
        middle(c, sans, cx, top - capk_dp(a, 2), capk_dp(a, 12), p->dim, s);
        sky_draw(c, (capk_box){ cx - icon / 2, top + capk_dp(a, 13), icon, icon }, f->hours[k].code, f->hours[k].day, p->face, a->dark);
        say_temp(t, sizeof t, f->hours[k].temp);
        middle(c, bold, cx, top + capk_dp(a, 41), small, p->ink, t);
    }
}

/* ------------------------------------------------------------------ input */

static void press_places(capk_app *a, const layout *L, float x, float y)
{
    if (capk_inside(L->go, x, y)) search(a);
    else if (capk_inside(L->here, x, y) && locating != 2) locate(a);
    else if (capk_inside(L->field, x, y)) capk_keyboard(a, 1, &edit);
}

static void tap_row(capk_app *a, const layout *L, float x, float y)
{
    int rh = row_h(a), i = (int)((y - (float)L->rows.y + list_y) / (float)rh);
    if (i < 0 || i >= rows()) return;
    capk_box r = { L->rows.x, L->rows.y + i * rh - (int)list_y, L->rows.w, rh - capk_dp(a, 2) };
    if (nfound > 0) pick(a, &found[i]);
    else if (capk_inside(bin_of(a, r), x, y)) forget(a, i);
    else if (mine.p[i].here) { mine.at = i; locate(a); }        /* it may be somewhere else now */
    else pick(a, &mine.p[i]);
}

static void back(capk_app *a)
{
    if (a->keyboard_up) capk_keyboard(a, 0, NULL);
    if (nfound >= 0) { nfound = -1; typed[0] = said[0] = 0; edit.cur = edit.sel = 0; list_y = 0; }     /* to one's own places first */
    else if (here()) show(a, 0);
    capk_redraw(a);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (places && capk_edit_input(a, &edit, e)) return 1;
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getKeyCode(e) != AKEYCODE_BACK || !places || (nfound < 0 && !here())) return 0;
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) back(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    if (capk_scroll_input(a, &scroll, places ? &list_y : &now_y, e, places ? L.rows : L.view, row_h(a))) {
        if (places) tap_row(a, &L, x, y);
        else if (known() && capk_inside(parts_of(a, &L).by, x, y - (float)L.view.y + now_y)) {
            if (capk_open_url(a, "https://open-meteo.com/")) capk_toast(a, "No app shows web pages");
        }
        capk_redraw(a);
        return 1;
    }
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (capk_inside(L.units, x, y)) {
        mine.fahrenheit = !mine.fahrenheit;
        save_mine(a);
        capk_widget_update(a);
    } else if (capk_inside(L.left, x, y)) {
        if (places) back(a);
        else show(a, 1);
    } else if (places) press_places(a, &L, x, y);
    else if (capk_inside(L.refresh, x, y)) { if (!asking) fetch(a); }
    else if (capk_inside(L.widget, x, y) && capk_widget_pin(a)) capk_toast(a, "Add it from the home screen: long press there, then Widgets");
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ starting */

static void on_tick(void *data)
{
    (void)data;
    if (!places) fetch_if_old(app);
    capk_redraw(app);                                           /* the time, and how old it is */
    capk_timer_start(&tick, 20000, on_tick, NULL);
}

static void on_life(int resumed)
{
    if (!resumed) { capk_timer_stop(&tick); return; }
    widgets = capk_widget_count(app);
    trouble[0] = 0;
    if (locating == 1) locate(app);                             /* the user has answered */
    on_tick(NULL);
}

void app_init(capk_app *a)
{
    app = a;
    if (!sans) {                        /* once per process */
        sans = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        if (!capk_load_into(a, "places", &mine, sizeof mine) || mine.version != VERSION || mine.n < 0 || mine.n > MOST || mine.at < 0 || mine.at >= MOST) {
            memset(&mine, 0, sizeof mine);
            char country[2] = "";
            if (a->config) AConfiguration_getCountry(a->config, country);
            mine.fahrenheit = !memcmp(country, "US", 2);
        }
        if (!capk_load_into(a, "forecast", &last, sizeof last)) last.version = 0;
        places = !mine.n;
    }
    capk_on_lifecycle(on_life);
    capk_widget(a, draw_widget, NULL);
    capk_job(a, capk_widget_count(a) > 0 ? EVERY : 0, on_job);
}
