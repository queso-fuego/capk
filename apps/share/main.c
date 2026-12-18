/* share: the phone's files in a browser on the same Wi-Fi, to download and to upload. While the
 * app is open it serves a page (server.c, on a thread of its own) at the address it shows, to
 * whoever types the code it shows; the address is there as a QR code too. Below are the files on their way and the last ones that were.
 * NEW CODE makes another code, and whoever was in is out. Leaving the app ends the server after
 * a few seconds, so that a glance elsewhere breaks nothing. */
#include "capk.h"
#include "server.h"
#include <android/window.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <unistd.h>

#define ROOT "/storage/emulated/0"
#define PORT 8080
#define LEAVE_MS 8000
#define LOOK_MS 3000                    /* how often to look whether the phone changed networks */

/* ------------------------------------------------------------------ state */

static capk_app *app;
static struct { char code[7], key[33]; } kept;      /* so that browsers stay in over a restart */
static int here, allowed;               /* the app is open; it may see all files */
static char url[40];                    /* "" while there is nothing to connect to */
static capk_qr url_qr;                  /* the same, for another phone's camera */
static char *page;
static size_t page_size;
static capk_font *font;
static capk_timer look, leave;

typedef struct {
    share_config cfg;
    uint32_t addr;
    int stop[2], stopping;
} run;
static run *now;                        /* the server's, from its start until its thread is done */

enum { PEER = SHARE_FAILED + 1 };       /* a line that is no file: its text is in path */
typedef struct {
    share_event e;
    int64_t start, end;                 /* CLOCK_MONOTONIC */
} line;
#define MAX_LINES 24
static line lines[MAX_LINES];           /* the newest first */
static int nlines;

static int moving(const line *l) { return l->e.what == SHARE_STARTED || l->e.what == SHARE_MOVED; }

/* ------------------------------------------------------------------ what the server tells */

static line *add_line(void)
{
    if (nlines < MAX_LINES) nlines++;
    memmove(lines + 1, lines, (size_t)(nlines - 1) * sizeof *lines);
    memset(lines, 0, sizeof *lines);
    lines->start = capk_now_ns();
    return lines;
}

static void on_event(void *data)        /* on the main thread */
{
    share_event *e = data;
    if (e->what == SHARE_SIGNED_IN || e->what == SHARE_LOCKED) {
        line *l = add_line();
        l->e = *e;
        snprintf(l->e.path, sizeof l->e.path, e->what == SHARE_LOCKED ? "Wrong codes from %s" : "%s connected", e->peer);
        l->e.what = PEER;
        LOGI("share: %s", l->e.path);
    } else {
        int i = 0;
        if (e->what == SHARE_STARTED) {
            /* a browser gets a video in many parts: one line for them all */
            while (i < nlines && (e->up || lines[i].e.up || moving(&lines[i]) || strcmp(lines[i].e.path, e->path))) i++;
            if (i < nlines) memmove(lines + i, lines + i + 1, (size_t)(--nlines - i) * sizeof *lines);
            add_line();
            i = 0;
        } else {
            while (i < nlines && !(moving(&lines[i]) && lines[i].e.id == e->id)) i++;
        }
        if (i < nlines) {
            lines[i].e = *e;
            lines[i].end = capk_now_ns();
        }
        if (e->what == SHARE_DONE || e->what == SHARE_FAILED)
            LOGI("share: %s %s %s, %lld bytes", e->up ? "from" : "to", e->peer,
                 e->what == SHARE_DONE ? "done" : "failed", (long long)e->done);
        if (e->what == SHARE_DONE && e->up) {
            char full[sizeof e->path + sizeof ROOT + 1];
            snprintf(full, sizeof full, ROOT "/%s", e->path);
            capk_media_scan(app, full);             /* for the gallery, if it is a picture */
        }
    }
    free(e);
    capk_redraw(app);
}

static void tell(void *user, const share_event *e)  /* on the server's thread */
{
    (void)user;
    share_event *copy = malloc(sizeof *copy);
    if (!copy) return;
    *copy = *e;
    if (capk_post(on_event, copy)) free(copy);
}

/* ------------------------------------------------------------------ starting and stopping */

/* the phone's address on the network that a computer can be on too: Wi-Fi, else the phone's own
   hotspot, a cable. Not the mobile network, and no VPN. 0: none */
static uint32_t find_address(void)
{
    static const char *const names[] = { "wlan", "swlan", "softap", "ap", "eth", "rndis", "usb", "ncm", "bt-pan" };
    struct ifaddrs *list;
    uint32_t found = 0;
    size_t best = sizeof names / sizeof *names;
    if (getifaddrs(&list)) { LOGE("share: no addresses: %s", strerror(errno)); return 0; }
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        for (size_t k = 0; k < best; k++)
            if (!strncmp(i->ifa_name, names[k], strlen(names[k]))) {
                found = ((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr.s_addr;
                best = k;
            }
    }
    freeifaddrs(list);
    return found;
}

static void new_code(void)
{
    unsigned char r[20];
    uint32_t n = 0;
    do {                                            /* every code as likely as the next */
        if (getrandom(r, sizeof r, 0) != (ssize_t)sizeof r) abort();
        memcpy(&n, r, sizeof n);
    } while (n >= 4294000000u);
    snprintf(kept.code, sizeof kept.code, "%06u", (unsigned)(n % 1000000));
    for (int i = 0; i < 16; i++) snprintf(kept.key + 2 * i, 3, "%02x", r[4 + i]);
}

static void work(void *data) { share_serve(&((run *)data)->cfg); }
static void match(void);

static void on_end(void *data)
{
    run *r = data;
    close(r->stop[0]);
    close(r->stop[1]);
    free(r);
    now = NULL;
    match();
}

static void start(uint32_t addr)
{
    run *r = calloc(1, sizeof *r);
    int port = PORT;
    if (!r) return;
    r->cfg = (share_config){ .root = ROOT, .page = page, .page_size = page_size, .tell = tell };
    r->cfg.listener = share_listen(addr, &port);
    if (r->cfg.listener < 0 || pipe2(r->stop, O_CLOEXEC)) {
        LOGE("share: cannot listen: %s", strerror(errno));
        if (r->cfg.listener >= 0) close(r->cfg.listener);
        free(r);
        return;                                     /* look tries again */
    }
    r->addr = addr;
    r->cfg.stop = r->stop[0];
    memcpy(r->cfg.code, kept.code, sizeof kept.code);
    memcpy(r->cfg.key, kept.key, sizeof kept.key);
    if (capk_thread(work, on_end, r)) {
        close(r->cfg.listener);
        close(r->stop[0]);
        close(r->stop[1]);
        free(r);
        return;
    }
    now = r;
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &addr, ip, sizeof ip);
    snprintf(url, sizeof url, "http://%s:%d", ip, port);
    capk_qr_make(&url_qr, url);
    LOGI("share: serving %s", url);
}

/* the server as it should be: none once the app is left, else one on the network there is, with
   the code there is. What the old one held, its port too, is free only when its thread is done */
static void match(void)
{
    uint32_t addr = here ? find_address() : 0;
    if (now && (now->addr != addr || strcmp(now->cfg.key, kept.key))) {
        if (!now->stopping) {
            now->stopping = 1;
            *url = 0;
            LOGI("share: stopping");
            if (write(now->stop[1], "", 1) != 1) LOGE("share: cannot stop the server");
            capk_redraw(app);
        }
    } else if (!now && addr) {
        start(addr);
        capk_redraw(app);
    }
}

static void on_look(void *data)
{
    (void)data;
    match();
    if (here) capk_timer_start(&look, LOOK_MS, on_look, NULL);
}

static void on_leave(void *data) { (void)data; here = 0; match(); }

static void on_life(int resumed)
{
    if (!resumed) { capk_timer_start(&leave, LEAVE_MS, on_leave, NULL); return; }
    capk_timer_stop(&leave);
    here = 1;
    allowed = capk_all_files(app, 0);               /* perhaps back from Settings */
    on_look(NULL);
    capk_redraw(app);
}

void app_init(capk_app *a)
{
    app = a;
    if (!capk_keep(a, &kept, sizeof kept) && !*kept.code) new_code();
    kept.code[6] = kept.key[32] = 0;
    if (!page) page = capk_asset(a, "page.html", &page_size);
    if (!font) font = capk_font_system("sans-serif");
    /* a phone that sleeps serves nothing */
    if (a->activity) ANativeActivity_setWindowFlags(a->activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
    capk_on_lifecycle(on_life);
}

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }
static int bar_h(capk_app *a) { return capk_dp(a, 48); }
static int margin(capk_app *a) { return capk_dp(a, 16); }
static capk_box theme_box(capk_app *a) { return capk_theme_box(a, scale(a), bar_h(a), capk_dp(a, 8), capk_dp(a, 6)); }
static int wide(capk_app *a) { return a->width > a->height; }

static capk_box content(capk_app *a)
{
    capk_box s = capk_safe(a);
    s.y += bar_h(a);
    s.h -= bar_h(a);
    return capk_inset(s, margin(a));
}
/* where to connect; then the files, below or, on a wide screen, beside it */
static capk_box where_box(capk_app *a)
{
    capk_box b = content(a);
    if (wide(a)) b.w = (b.w - margin(a)) / 2;
    b.h = capk_dp(a, allowed ? 226 : 268);
    return b;
}
static capk_box files_box(capk_app *a)
{
    capk_box b = content(a), w = where_box(a);
    if (wide(a)) { b.x += w.w + margin(a); b.w -= w.w + margin(a); }
    else { b.y += w.h + margin(a); b.h -= w.h + margin(a); }
    return b;
}
static int nbuttons(void) { return allowed ? 1 : 2; }
static capk_box button(capk_app *a, int i)          /* 0 new code, 1 allow files */
{
    capk_box w = where_box(a), row = { w.x, w.y + capk_dp(a, 182), w.w, capk_dp(a, 44) };
    return capk_cell(row, i, nbuttons(), capk_dp(a, 8));
}

/* ------------------------------------------------------------------ draw */

typedef struct { uint32_t bg, bar, bar_key, ink, soft, accent, key, track, bad; } palette;
static const palette light = {
    RGB(238, 242, 239), RGB(31, 122, 77), RGB(52, 146, 99), RGB(29, 36, 32), RGB(93, 105, 99),
    RGB(31, 122, 77), RGB(208, 217, 211), RGB(208, 217, 211), RGB(179, 38, 30),
};
static const palette dark = {
    RGB(21, 26, 23), RGB(24, 84, 55), RGB(40, 110, 75), RGB(227, 234, 229), RGB(152, 165, 157),
    RGB(104, 200, 148), RGB(46, 56, 50), RGB(50, 60, 54), RGB(255, 154, 144),
};

static void bytes(char *d, size_t n, int64_t v)
{
    static const char *const units[] = { "kB", "MB", "GB", "TB" };
    if (v < 1000) { snprintf(d, n, "%d B", (int)v); return; }
    double x = (double)v / 1000;
    int i = 0;
    for (; x >= 999.5 && i < 3; i++) x /= 1000;
    snprintf(d, n, "%.*f %s", x < 9.95 ? 1 : 0, x, units[i]);
}

static void draw_where(capk_app *a, capk_canvas *c, const palette *p)
{
    capk_box w = where_box(a);
    int px = capk_dp(a, 16), s = scale(a);
    if (!*url) {
        capk_font_wrap(c, font, w, px, p->ink,
                       now ? "One moment ..." : "No Wi-Fi.\nJoin the network that the computer is on, or turn on this "
                       "phone's hotspot and join that with the computer.", NULL, NULL);
    } else {
        capk_font_cut(c, font, w.x, w.y, w.w, px, p->soft, "On a computer on this Wi-Fi, open");
        int big = capk_dp(a, 30);
        while (big > px && capk_font_width(font, big, url) > w.w) big--;
        capk_box at = { w.x, w.y + capk_dp(a, 24), w.w, capk_dp(a, 44) };
        capk__ui_note(at, url);                     /* for the device test */
        capk_font_text(c, font, at.x, at.y, big, p->accent, url);
        capk_font_cut(c, font, w.x, w.y + capk_dp(a, 78), w.w - capk_dp(a, 116), px, p->soft,
                      "and type this code");
        char code[8];
        snprintf(code, sizeof code, "%.3s %.3s", kept.code, kept.code + 3);
        int side = capk_dp(a, 100);
        capk_qr_draw(c, &url_qr, (capk_box){ w.x + w.w - side, w.y + capk_dp(a, 74), side, side });
        at.y = w.y + capk_dp(a, 100);
        at.h = capk_dp(a, 70);
        at.w = w.w - side - px;
        capk__ui_note(at, code);
        for (big = capk_dp(a, 56); big > px && capk_font_width(font, big, code) > at.w; ) big--;
        capk_font_text(c, font, at.x, at.y, big, p->ink, code);
    }
    s = capk_text_fit(s, 1, button(a, 0).w - capk_dp(a, 8), allowed ? "NEW CODE" : "ALLOW FILES");
    capk_button(c, button(a, 0), s, p->key, p->ink, "NEW CODE");
    if (allowed) return;
    capk_button(c, button(a, 1), s, light.bar, RGB(255, 255, 255), "ALLOW FILES");
    capk_box b = button(a, 0), note = { w.x, b.y + b.h + capk_dp(a, 8), w.w, capk_dp(a, 36) };
    capk_font_wrap(c, font, note, capk_dp(a, 14), p->soft,
                   "Uploads work. To download the phone's own files, allow Share to see them.", NULL, NULL);
}

static void describe(const line *l, char *d, size_t n)
{
    const share_event *e = &l->e;
    char done[16], total[16], speed[16] = "";
    double s = (double)(l->end - l->start) / 1e9;
    bytes(done, sizeof done, e->done);
    bytes(total, sizeof total, e->total);
    if (s > 0.5) bytes(speed, sizeof speed, (int64_t)((double)e->done / s));
    if (e->what == SHARE_FAILED) snprintf(d, n, "%s %s, stopped after %s of %s", e->up ? "From" : "To", e->peer, done, total);
    else if (e->what == SHARE_DONE) snprintf(d, n, "%s %s, %s", e->up ? "From" : "To", e->peer, total);
    else snprintf(d, n, "%s %s, %s of %s%s%s%s", e->up ? "From" : "To", e->peer, done, total, *speed ? ", " : "",
                  speed, *speed ? "/s" : "");
}

/* l at y: how high it is */
static int draw_line(capk_app *a, capk_canvas *c, const palette *p, const line *l, capk_box f, int y)
{
    int px = capk_dp(a, 16), small = capk_dp(a, 14), thin = capk_dp(a, 4), gap = capk_dp(a, 10);
    if (l->e.what == PEER) {
        capk_font_cut(c, font, f.x, y, f.w, small, p->soft, l->e.path);
        return capk_font_line(font, small) + gap;
    }
    char text[128];
    const char *name = strrchr(l->e.path, '/');
    int h = capk_font_line(font, px);
    describe(l, text, sizeof text);
    capk_font_cut(c, font, f.x, y, f.w, px, p->ink, name ? name + 1 : l->e.path);
    capk_font_cut(c, font, f.x, y + h, f.w, small, l->e.what == SHARE_FAILED ? p->bad : p->soft, text);
    h += capk_font_line(font, small);
    if (moving(l)) {
        int w = l->e.total ? (int)((double)f.w * (double)l->e.done / (double)l->e.total) : f.w;
        capk_rect(c, f.x, y + h + thin, f.w, thin, p->track);
        capk_rect(c, f.x, y + h + thin, w, thin, p->accent);
        h += 2 * thin;
    }
    return h + gap;
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    int s = scale(a), under = a->dark ? 0 : a->safe_top;
    capk_clear(c, p->bg);
    capk_rect(c, 0, under, c->w, a->safe_top + bar_h(a) - under, p->bar);
    capk_text(c, a->safe_left + margin(a), a->safe_top + (bar_h(a) - 7 * s) / 2, s, RGB(255, 255, 255), "SHARE");
    capk_theme_button(c, a, theme_box(a), s, p->bar_key, RGB(255, 255, 255));
    draw_where(a, c, p);

    /* the files on their way first, then the rest, as far as there is room */
    capk_box f = files_box(a);
    int y = f.y, room = capk_dp(a, 52);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < nlines && y + room <= f.y + f.h; i++)
            if (moving(&lines[i]) == !pass) y += draw_line(a, c, p, &lines[i], f, y);
}

/* ------------------------------------------------------------------ input */

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN) return 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (capk_inside(theme_box(a), x, y)) {
        capk_set_theme(a, a->theme + 1);
    } else if (capk_inside(button(a, 0), x, y)) {
        new_code();
        match();
        capk_redraw(a);
    } else if (!allowed && capk_inside(button(a, 1), x, y)) {
        capk_all_files(a, 1);
    }
    return 1;
}
