/* blue: the Bluetooth LE devices around, and what they say (capk_ble_scan and capk_ble_connect).
 *   LIST   those that are heard, the strongest first
 *   ONE    one of them: how strong it is, what it tells everybody; and once connected, its values
 * What their bytes mean is in ble.c. */
#include "ble.h"
#include "capk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAY "android.permission.BLUETOOTH_SCAN"

enum { MOST = 300, PAST = 60, DATA = 256, VALUES = 256, SAID = 400 };
enum { QUIET = 15, GONE = 60 };         /* s: a device not heard for so long is dim, and then off the list */

typedef struct {
    char address[18], name[64];
    int paired, connectable, heard;     /* heard: at least once */
    int64_t ns;                         /* when it was heard last, as `listened` */
    float rssi;                         /* smoothed, */
    float rank;                         /* and what the list goes by, which follows it in steps */
    int8_t past[PAST];                  /* one a second, the last one at now % PAST; 0: not heard */
    advert ad;
    uint8_t data[DATA];
    int size, look, power;              /* the last two: from any of its advertisements */
} device;

static capk_app *app;
static capk_font *sans, *bold;
static device *seen[MOST];              /* in the list's order */
static int nseen, near_by;              /* near_by: how many of them are heard now */
static int no_ble, allowed, paused, named;      /* paused: with PAUSE. named: only those with a name */
static int64_t listened, ticked;        /* ns: for how long it has scanned, the time that all here goes by */
static int now;                         /* that in seconds */
static capk_scroll scroll;
static float list_y, one_y;
static device *one;                     /* NULL: the list */
static capk_timer tick;

enum { APART, TRYING, OPEN };
static struct {
    int state;
    char why[64];                       /* how the last one ended */
    struct { char text[SAID]; int asked, listening, failed; int64_t since; } value[VALUES];     /* since: asked */
} conn;

/* ------------------------------------------------------------------ the devices */

static void remove_at(int i)
{
    free(seen[i]);
    memmove(&seen[i], &seen[i + 1], (size_t)(--nseen - i) * sizeof *seen);
}

static device *find(const char *address)
{
    for (int i = 0; i < nseen; i++) if (!strcmp(seen[i]->address, address)) return seen[i];
    if (nseen == MOST) {                /* the one that has been silent for longest makes room */
        int old = -1;
        for (int i = 0; i < nseen; i++)
            if (seen[i] != one && !seen[i]->paired && (old < 0 || seen[i]->ns < seen[old]->ns)) old = i;
        if (old < 0) return NULL;
        remove_at(old);
    }
    device *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    snprintf(d->address, sizeof d->address, "%s", address);
    d->power = NO_POWER;
    ble_parse(&d->ad, NULL, 0);
    return seen[nseen++] = d;
}

static int silent_s(const device *d) { return d->heard ? (int)((listened - d->ns) / 1000000000) : GONE; }

static void on_near(capk_app *a, const capk_ble_device *b)
{
    device *d = b ? find(b->address) : NULL;
    if (!d) { capk_redraw(a); return; }
    if (b->name[0]) snprintf(d->name, sizeof d->name, "%s", b->name);
    if (b->paired) { d->paired = d->connectable = 1; return; }
    d->connectable = b->connectable;
    d->size = b->size < DATA ? b->size : DATA;
    memcpy(d->data, b->data, (size_t)d->size);
    ble_parse(&d->ad, d->data, d->size);
    if (d->ad.name[0] && !d->paired) strcpy(d->name, d->ad.name);
    if (d->ad.look) d->look = d->ad.look;
    d->ad.look = d->look;
    if (d->ad.power != NO_POWER) d->power = d->ad.power;
    if (b->rssi < 0 && b->rssi > -127) {                /* 127: it could not be told */
        float r = (float)b->rssi;
        if (silent_s(d) >= QUIET) d->rssi = d->rank = r;
        d->rssi += (r - d->rssi) * 0.2f;
        if (fabsf(d->rssi - d->rank) > 6) d->rank = d->rssi;
        d->past[now % PAST] = (int8_t)d->rssi;
        if (!near_by) LOGI("blue: a device is heard");
        near_by += !d->heard;
        d->heard = 1;
        d->ns = listened;
    }
}

/* the strongest first; those that are not heard, only paired, at the end */
static int by_rank(const void *a, const void *b)
{
    const device *x = *(device *const *)a, *y = *(device *const *)b;
    if (x->heard != y->heard) return y->heard - x->heard;
    if (x->rank != y->rank) return x->rank < y->rank ? 1 : -1;
    return strcmp(x->address, y->address);
}

/* the i-th row's device, of those that the list shows */
static device *row_at(int i)
{
    for (int k = 0; k < nseen; k++) if ((!named || seen[k]->name[0]) && !i--) return seen[k];
    return NULL;
}
static int rows(void)
{
    int n = 0;
    for (int k = 0; k < nseen; k++) n += !named || seen[k]->name[0];
    return n;
}

/* ------------------------------------------------------------------ the connection */

static const char *reason(int status)
{
    switch (status) {
    case 0: return "Disconnected";
    case 8: return "It went out of reach";
    case 19: return "It hung up";
    case 2: case 3: case 6: return "It does not allow that";
    case 5: case 14: case 15: case 137: return "Only for a paired phone";
    case 62: case 133: case 147: return "It does not answer";
    }
    return "It failed";
}

static void ask_value(capk_app *a, int i)
{
    if (conn.value[i].asked) return;
    conn.value[i].asked = !capk_ble_read(a, i);
    conn.value[i].since = capk_now_ns();
}

static void on_link(capk_app *a, const capk_ble_event *e)
{
    capk_redraw(a);
    if (e->what == CAPK_BLE_CLOSED) {
        conn.state = APART;
        snprintf(conn.why, sizeof conn.why, "%s", reason(e->status));
        LOGI("blue: closed, %d", e->status);
    } else if (e->what == CAPK_BLE_OPEN) {
        conn.state = OPEN;
        memset(conn.value, 0, sizeof conn.value);
        /* what it says of itself. The rest is for the user to ask for: some of it makes Android want to pair */
        const capk_ble_value *v;
        for (int i = 0; i < VALUES && (v = capk_ble_value_at(i)); i++) {
            int in = ble_short(v->service);
            if ((in == 0x1800 || in == 0x180a || (in == 0x180f && one && one->paired)) && v->can & CAPK_BLE_READ)
                ask_value(a, i);
        }
    } else if (e->value < VALUES) {
        conn.value[e->value].asked = 0;
        conn.value[e->value].failed = e->what == CAPK_BLE_FAILED;
        if (e->what == CAPK_BLE_FAILED) {
            conn.value[e->value].listening = 0;
            snprintf(conn.value[e->value].text, SAID, "%s", reason(e->status));
            LOGI("blue: value %d failed, %d", e->value, e->status);
        } else {
            ble_say(conn.value[e->value].text, SAID, capk_ble_value_at(e->value)->id, e->data, e->size);
        }
    }
}

static void connect_to(capk_app *a, device *d)
{
    conn.why[0] = 0;
    one_y = 0;
    conn.state = TRYING;
    if (!capk_ble_connect(a, d->address, on_link)) return;
    conn.state = APART;
    strcpy(conn.why, "It cannot be connected to");
}

static void leave(capk_app *a)                  /* back to the list */
{
    if (conn.state) capk_ble_disconnect(a);
    conn.state = APART;
    conn.why[0] = 0;
    one = NULL;
    one_y = 0;
    scroll = (capk_scroll){ 0 };
    capk_animate(a, 0);
    capk_redraw(a);
}

/* ------------------------------------------------------------------ layout */

typedef struct {
    capk_box left, theme;               /* left: which ones, or BACK */
    capk_box status;                    /* LIST: how many; ONE: what it is */
    capk_box key, all;                  /* PAUSE and the like, or CONNECT and READ ALL */
    capk_box chart, rows;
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
    L.left = (capk_box){ S.x, S.y, capk_dp(a, 104), bh };
    int y = S.y + bh + g, h = S.y + S.h - y;
    capk_box keys = { S.x, S.y + S.h - kh, S.w, kh };
    if (S.w > S.h) {                                    /* the rows at the right */
        int w = S.w * 2 / 5, x = S.x + w + g;
        keys.w = w;
        L.status = (capk_box){ S.x, y, w, capk_dp(a, 66) };
        L.chart = (capk_box){ S.x, y + L.status.h + g, w, keys.y - g - (y + L.status.h + g) };
        L.rows = (capk_box){ x, y, S.x + S.w - x, h };
    } else {
        L.status = (capk_box){ S.x, y, S.w, capk_dp(a, one ? 66 : 26) };
        y += L.status.h + g;
        if (one) L.chart = (capk_box){ S.x, y, S.w, h / 5 < capk_dp(a, 110) ? h / 5 : capk_dp(a, 110) };
        if (one) y += L.chart.h + g;
        L.rows = (capk_box){ S.x, y, S.w, keys.y - g - y };
    }
    L.key = keys;
    if (one && conn.state == OPEN) {
        L.key = capk_cell(keys, 0, 2, g);
        L.all = capk_cell(keys, 1, 2, g);
    }
    return L;
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bg, face, grid, ink, dim, key, go, go_ink, bar, off, warn; } palette;
static const palette light = {
    .bg = RGB(236, 238, 242), .face = RGB(250, 250, 251), .grid = RGB(222, 226, 232), .ink = RGB(28, 34, 44),
    .dim = RGB(98, 107, 121), .key = RGB(211, 217, 226), .go = RGB(24, 92, 190), .go_ink = RGB(255, 255, 255),
    .bar = RGB(30, 110, 215), .off = RGB(204, 210, 219), .warn = RGB(178, 78, 0),
};
static const palette dark = {
    .bg = RGB(14, 17, 23), .face = RGB(24, 28, 36), .grid = RGB(42, 48, 59), .ink = RGB(232, 236, 242),
    .dim = RGB(141, 151, 167), .key = RGB(41, 48, 61), .go = RGB(32, 98, 200), .go_ink = RGB(255, 255, 255),
    .bar = RGB(94, 164, 255), .off = RGB(56, 64, 78), .warn = RGB(255, 170, 74),
};

/* s at x, y, cut off at w; returns the y below it */
static int line(capk_canvas *c, capk_font *f, int x, int y, int w, int px, uint32_t color, const char *s)
{
    capk_font_cut(c, f, x, y, w, px, color, s);
    return y + capk_font_line(f, px);
}

/* what is said of it below its name: its sort, its maker */
static void about(char *s, size_t n, const device *d)
{
    const char *sort = ble_guess(&d->ad), *maker = ble_made_by(&d->ad);
    if (sort && maker && !strcmp(sort, maker)) maker = NULL;
    if (sort || maker) snprintf(s, n, "%s%s%s", sort ? sort : "", sort && maker ? ", " : "", maker ? maker : "");
    else if (d->ad.maker >= 0) snprintf(s, n, "Maker %04x", (unsigned)d->ad.maker);
    else if (d->ad.nservices) snprintf(s, n, "%s", ble_service(d->ad.service[0]));
    else snprintf(s, n, d->paired ? "Paired" : "Says nothing of itself");
}

static void draw_bars(capk_canvas *c, const capk_app *a, const palette *p, int x, int y, const device *d)
{
    int on = !d->heard || silent_s(d) >= QUIET ? 0 : d->rssi >= -60 ? 4 : d->rssi >= -72 ? 3 : d->rssi >= -84 ? 2 : 1;
    int w = capk_dp(a, 4), g = capk_dp(a, 2), h = capk_dp(a, 5);
    for (int i = 0; i < 4; i++) capk_rect(c, x + i * (w + g), y + (3 - i) * h, w, (i + 1) * h, i < on ? p->bar : p->off);
}

static void draw_list(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    int rh = row_h(a), big = capk_dp(a, 17), small = capk_dp(a, 13), pad = capk_dp(a, 10), n = rows();
    capk_scroll_move(a, &scroll, &list_y, n * rh - L->rows.h);
    capk_canvas in = *c;                                /* so that a row half out of the list is cut there */
    in.px += (size_t)L->rows.y * (size_t)c->stride;
    in.h = L->rows.h > 0 ? L->rows.h : 0;
    for (int i = (int)(list_y / (float)rh); i < n; i++) {
        int y = i * rh - (int)list_y, x = L->rows.x + pad;
        if (y >= in.h) break;
        const device *d = row_at(i);
        char s[96], t[24] = "";
        int off = !d->heard || silent_s(d) >= QUIET;
        capk_rect(&in, L->rows.x, y, L->rows.w, rh - capk_dp(a, 2), p->face);
        draw_bars(&in, a, p, x, y + capk_dp(a, 21), d);
        x += capk_dp(a, 34);
        if (d->heard) snprintf(t, sizeof t, "%.0f dBm", (double)d->rssi);
        int right = L->rows.x + L->rows.w - pad, w = right - x, tw = capk_font_width(sans, small, t);
        about(s, sizeof s, d);
        int below = line(&in, bold, x, y + capk_dp(a, 9), w - tw - pad, big, off ? p->dim : p->ink, d->name[0] ? d->name : d->address);
        capk_font_text(&in, sans, right - tw, y + capk_dp(a, 12), small, p->dim, t);
        if (d->paired && strcmp(s, "Paired")) strncat(s, ", paired", sizeof s - strlen(s) - 1);
        line(&in, sans, x, below, w, small, p->dim, s);
        capk_access(&in, (capk_box){ L->rows.x, y, L->rows.w, rh - capk_dp(a, 2) }, CAPK_BUTTON, NULL);
    }
    capk_scroll_bar(c, a, list_y, n * rh, L->rows, p->key);
}

static void draw_list_screen(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    char s[96];
    const char *key = paused ? "SCAN" : "PAUSE";
    int state = capk_ble_status(), warn = 1, go = 1;
    if (no_ble) snprintf(s, sizeof s, "This phone has no Bluetooth LE");
    else if (!allowed) { snprintf(s, sizeof s, "It may not look for nearby devices"); key = "ALLOW"; }
    else if (state == 0) { snprintf(s, sizeof s, "Bluetooth is off"); key = "TURN ON"; }
    else if (state == -2) snprintf(s, sizeof s, "Android does not let it scan now");
    else {
        warn = 0;
        go = paused;
        snprintf(s, sizeof s, paused ? "Paused, %d heard" : near_by ? "%d heard" : "Listening...", near_by);
    }
    line(c, sans, L->status.x, L->status.y, L->status.w, capk_dp(a, 17), warn ? p->warn : p->ink, s);
    draw_list(c, a, p, L);
    if (!no_ble) capk_button_fit(c, a, L->key, scale(a), go ? p->go : p->key, go ? p->go_ink : p->ink, key);
}

/* the last minute */
static void draw_chart(capk_canvas *c, const capk_app *a, const palette *p, capk_box b, const device *d)
{
    int small = capk_dp(a, 12), m = capk_dp(a, 6), thin = capk_dp(a, 1);
    if (b.h < 4 * m) return;
    int left = capk_font_width(sans, small, "-100") + 2 * m;            /* of the bars: the scale is there */
    capk_rect(c, b.x, b.y, b.w, b.h, p->face);
    const float top = -30, low = -100;
    for (int v = -40; v > -100; v -= 20) {
        int y = b.y + (int)((top - (float)v) / (top - low) * (float)b.h), h = capk_font_line(sans, small);
        char t[16];
        snprintf(t, sizeof t, "%d", v);
        capk_rect(c, b.x + left, y, b.w - left, thin, p->grid);
        if (b.h > 4 * h) capk_font_text(c, sans, b.x + m, y - h / 2 < b.y ? b.y : y - h / 2, small, p->dim, t);
    }
    for (int i = 0; i < PAST; i++) {
        int v = d->past[(now + 1 + i) % PAST];
        if (!v) continue;
        float up = ((float)v - low) / (top - low);
        int h = (int)(fminf(fmaxf(up, 0.02f), 1) * (float)b.h), w = b.w - left;
        int x0 = b.x + left + w * i / PAST, x1 = b.x + left + w * (i + 1) / PAST;
        capk_rect(c, x0, b.y + b.h - h, x1 - x0 - thin, h, p->bar);
    }
    char say[64];
    if (d->heard && silent_s(d) < QUIET) snprintf(say, sizeof say, "Signal: %.0f dBm", (double)d->rssi);
    else snprintf(say, sizeof say, "Signal: not heard now");
    capk_access(c, b, CAPK_TEXT, say);
}

/* the rows of ONE, on c, that part of the whole screen's canvas where they are in sight, from top on. With
   c NULL they are only measured, and the value whose button is at px, py is looked for */
typedef struct { capk_canvas *c, *whole; capk_app *a; const palette *p; capk_box view; int top, y; float px, py; int hit, listen; } page;

static void put_heading(page *g, const char *s)
{
    int px = capk_dp(g->a, 14), top = g->y + capk_dp(g->a, 10);
    if (g->c) capk_font_cut(g->c, bold, g->view.x + capk_dp(g->a, 4), top - (int)one_y, g->view.w - capk_dp(g->a, 8), px, g->p->bar, s);
    g->y = top + capk_font_line(bold, px) + capk_dp(g->a, 4);
}

/* value: its number, whose buttons are at the right; -1: none */
static void put_row(page *g, const char *name, const char *text, int value)
{
    enum { LINES = 6 };
    const capk_ble_value *v = value >= 0 ? capk_ble_value_at(value) : NULL;
    int pad = capk_dp(g->a, 10), small = capk_dp(g->a, 13), big = capk_dp(g->a, 16), gap = capk_dp(g->a, 6);
    int kw = capk_dp(g->a, 84), kh = capk_dp(g->a, 38), x = g->view.x + pad, y = g->y - (int)one_y;
    int read = v && v->can & CAPK_BLE_READ, listen = v && v->can & CAPK_BLE_LISTEN, keys = read + listen;
    int w = g->view.w - 2 * pad - (keys ? kw + pad : 0), nl = 0, starts[LINES + 1] = { 0 }, end = (int)strlen(text);
    while (nl < LINES && starts[nl] < end) { starts[nl + 1] = capk_font_break(sans, big, w, text, starts[nl], end); nl++; }
    int th = capk_font_line(sans, small) + nl * capk_font_line(sans, big), least = keys * kh + (keys - 1) * gap;
    int h = (th > least ? th : least) + 2 * pad;
    if (g->c && y < g->view.h && y + h > 0) {
        capk_rect(g->c, g->view.x, y, g->view.w, h, g->p->face);
        int ty = line(g->c, sans, x, y + pad, w, small, g->p->dim, name);
        for (int i = 0; i < nl; i++) {
            char s[SAID + 4];
            int k = starts[i + 1] - starts[i];
            while (k && text[starts[i] + k - 1] == ' ') k--;            /* where the line is broken */
            snprintf(s, sizeof s, "%.*s%s", k, text + starts[i], i == LINES - 1 && starts[i + 1] < end ? "..." : "");
            ty = line(g->c, sans, x, ty, w, big, value >= 0 && conn.value[value].failed ? g->p->warn : g->p->ink, s);
        }
        char say[SAID + 128];
        snprintf(say, sizeof say, "%s: %s", name, text[0] ? text : "not read");
        capk_access(g->c, (capk_box){ g->view.x, y, w + pad, h }, CAPK_TEXT, say);
    }
    for (int i = 0; i < keys; i++) {
        int is_listen = i || !read, on = is_listen && conn.value[value].listening;
        capk_box k = { g->view.x + g->view.w - pad - kw, y + pad + i * (kh + gap), kw, kh };
        if (g->c && k.y >= 0 && k.y + k.h <= g->view.h) {       /* one that is half out of sight cannot be hit */
            const char *label = is_listen ? on ? "STOP" : "LISTEN" : conn.value[value].asked ? "..." : "READ";
            char say[128];
            k.y += g->top;
            capk_button_fit(g->whole, g->a, k, scale(g->a), on ? g->p->go : g->p->key, on ? g->p->go_ink : g->p->ink, label);
            snprintf(say, sizeof say, "%s %s", is_listen ? on ? "Stop listening to" : "Listen to" : "Read", name);
            capk_access_is(0, say);
        }
        if (!g->c && capk_inside(k, g->px, g->py) && k.y >= 0 && k.y + k.h <= g->view.h) { g->hit = value; g->listen = is_listen; }
    }
    g->y += h + capk_dp(g->a, 2);
}

static void put_told(page *g, const device *d)          /* what it tells everybody */
{
    char s[SAID];
    if (conn.why[0]) put_row(g, "Connection", conn.why, -1);
    put_heading(g, "What it tells everybody");
    about(s, sizeof s, d);
    put_row(g, "Seems to be", s, -1);
    if (d->ad.maker >= 0) {
        const char *m = ble_maker_name(d->ad.maker);
        char t[64];
        snprintf(t, sizeof t, "Data by %s", m ? m : "a maker");
        if (m) ble_hex(s, sizeof s, d->ad.said, d->ad.nsaid);
        else { int k = snprintf(s, sizeof s, "%04x: ", (unsigned)d->ad.maker); ble_hex(s + k, sizeof s - (size_t)k, d->ad.said, d->ad.nsaid); }
        put_row(g, t, s, -1);
    }
    for (int i = 0; i < d->ad.nservices; i++) put_row(g, "Service", ble_service(d->ad.service[i]), -1);
    if (d->power != NO_POWER) {
        snprintf(s, sizeof s, "%d dBm", d->power);
        put_row(g, "Sends with", s, -1);
    }
    put_row(g, "Can be connected to", d->connectable ? "Yes" : "No", -1);
    if (d->size) {
        ble_hex(s, sizeof s, d->data, d->size);
        put_row(g, "The bytes", s, -1);
    }
}

static void put_values(page *g)
{
    const capk_ble_value *v;
    char last[UUID_TEXT] = "";
    for (int i = 0; i < VALUES && (v = capk_ble_value_at(i)); i++) {
        if (strcmp(last, v->service)) put_heading(g, ble_service(v->service));
        strcpy(last, v->service);
        const char *text = conn.value[i].text;
        /* the device may insist on being paired: Android asks that where it likes, and the answer waits for it */
        if (conn.value[i].asked && capk_now_ns() - conn.value[i].since > 3000000000)
            text = "Waiting. Android may be asking to pair the two: see its notifications";
        if (!text[0]) text = conn.value[i].asked ? "..." : v->can & CAPK_BLE_READ ? "" : v->can & CAPK_BLE_LISTEN ? conn.value[i].listening ? "listening..." : ""
                             : "can only be written";
        put_row(g, ble_value(v->id), text, i);
    }
}

/* all of the rows; the height */
static int put_rows(page *g)
{
    g->y = 0;
    g->hit = -1;
    if (conn.state == OPEN) put_values(g);
    else put_told(g, one);
    return g->y;
}

static void draw_one(capk_canvas *c, capk_app *a, const palette *p, const layout *L)
{
    char s[96];
    about(s, sizeof s, one);
    int y = line(c, bold, L->status.x, L->status.y, L->status.w, capk_dp(a, 21), p->ink, one->name[0] ? one->name : one->address);
    y = line(c, sans, L->status.x, y, L->status.w, capk_dp(a, 14), p->dim, s);
    snprintf(s, sizeof s, "%s%s", one->address, one->paired ? ", paired" : "");
    line(c, sans, L->status.x, y, L->status.w, capk_dp(a, 14), p->dim, s);
    draw_chart(c, a, p, L->chart, one);

    capk_canvas in = *c;
    in.px += (size_t)L->rows.y * (size_t)c->stride;
    in.h = L->rows.h > 0 ? L->rows.h : 0;
    page g = { .a = a, .p = p, .view = { L->rows.x, 0, L->rows.w, in.h } };
    int all = put_rows(&g);
    capk_scroll_move(a, &scroll, &one_y, all - in.h);
    g.c = &in;
    g.whole = c;
    g.top = L->rows.y;
    put_rows(&g);
    capk_scroll_bar(c, a, one_y, all, L->rows, p->key);

    int go = conn.state == APART && one->connectable;
    if (conn.state || one->connectable)
        capk_button_fit(c, a, L->key, scale(a), go ? p->go : p->key, go ? p->go_ink : p->ink,
                        conn.state == OPEN ? "DISCONNECT" : conn.state == TRYING ? "CONNECTING..." : "CONNECT");
    if (conn.state == TRYING) capk_access_is(0, "Connecting. Cancel");
    if (conn.state == OPEN) capk_button_fit(c, a, L->all, scale(a), p->go, p->go_ink, "READ ALL");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    int s = scale(a);
    capk_clear(c, p->bg);
    if (one) draw_one(c, a, p, &L);
    else draw_list_screen(c, a, p, &L);
    capk_button_fit(c, a, L.left, s, p->key, p->ink, one ? "BACK" : named ? "NAMED" : "ALL");
    if (!one) capk_access_is(0, named ? "Shown: those with a name" : "Shown: all devices");
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);
}

/* ------------------------------------------------------------------ input */

static void press_key(capk_app *a)
{
    if (one) {
        conn.why[0] = 0;
        if (conn.state) { capk_ble_disconnect(a); conn.state = APART; one_y = 0; }
        else if (one->connectable) connect_to(a, one);
    } else if (no_ble) return;
    else if (!allowed) capk_permission(a, MAY, 1);
    else if (capk_ble_status() == 0 && !paused) {
        if (capk_ble_turn_on(a)) capk_toast(a, "Switch Bluetooth on in the phone's settings");
    } else {
        paused = !paused;
        if (paused) capk_ble_scan_stop(a);
        else capk_ble_scan(a, on_near);
    }
}

static void press_value(capk_app *a, int i, int listen)
{
    if (i < 0 || i >= VALUES) return;
    if (!listen) ask_value(a, i);
    else if (!capk_ble_listen(a, i, !conn.value[i].listening)) conn.value[i].listening = !conn.value[i].listening;
}

static void read_all(capk_app *a)
{
    const capk_ble_value *v;
    for (int i = 0; i < VALUES && (v = capk_ble_value_at(i)); i++) if (v->can & CAPK_BLE_READ) press_value(a, i, 0);
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getKeyCode(e) != AKEYCODE_BACK || !one) return 0;
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) leave(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    if (capk_scroll_input(a, &scroll, one ? &one_y : &list_y, e, L.rows, row_h(a))) {
        if (one) {
            page g = { .a = a, .view = { L.rows.x, 0, L.rows.w, L.rows.h }, .px = x, .py = y - (float)L.rows.y };
            put_rows(&g);
            press_value(a, g.hit, g.listen);
        } else {
            device *d = row_at((int)((y - (float)L.rows.y + list_y) / (float)row_h(a)));
            if (d) { one = d; one_y = 0; conn.why[0] = 0; scroll = (capk_scroll){ 0 }; capk_animate(a, 0); }
        }
        capk_redraw(a);
        return 1;
    }
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (capk_inside(L.left, x, y)) {
        if (one) leave(a);
        else { named = !named; list_y = 0; }
    } else if (capk_inside(L.key, x, y)) press_key(a);
    else if (conn.state == OPEN && capk_inside(L.all, x, y)) read_all(a);
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ starting */

/* twice a second while the app is on the screen */
static void on_tick(void *data)
{
    (void)data;
    int64_t t = capk_now_ns();
    if (ticked && capk_ble_status() == 1) listened += t - ticked;
    ticked = t;
    int s = (int)(listened / 1000000000);
    if (s != now) {
        if (s - now > PAST) now = s - PAST;
        while (now < s) { now++; for (int i = 0; i < nseen; i++) seen[i]->past[now % PAST] = 0; }
        near_by = 0;
        for (int i = nseen - 1; i >= 0; i--) {
            device *d = seen[i];
            int silent = silent_s(d);
            if (d->heard && silent < 2) d->past[now % PAST] = (int8_t)d->rssi;  /* some speak only now and then */
            if (silent >= GONE && d != one) {
                if (d->paired) d->heard = 0;
                else remove_at(i);
            } else near_by += d->heard && silent < QUIET;
        }
        /* not under a finger, and not so often that no row could be hit */
        if (now % 2 == 0 && !one && !scroll.on) qsort(seen, (size_t)nseen, sizeof *seen, by_rank);
    }
    capk_redraw(app);
    capk_timer_start(&tick, 500, on_tick, NULL);
}

static void on_life(int resumed)
{
    if (!resumed) { capk_timer_stop(&tick); return; }
    allowed = capk_permission(app, MAY, 0);
    LOGI("blue: %s", allowed ? "may scan" : "no permission to scan");
    ticked = 0;                                         /* the time away does not count */
    on_tick(NULL);
}

void app_init(capk_app *a)
{
    app = a;
    if (!sans) {
        sans = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
    }
    if (!paused) no_ble = capk_ble_scan(a, on_near) != 0;
    capk_on_lifecycle(on_life);
}
