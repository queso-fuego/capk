/* video: plays the videos on the phone. A wall of them, each with a picture from it; and the one
 * that plays, over the whole screen, with buttons that come and go at a tap. The pictures are
 * capk_video's, drawn by the GPU; the sound is the music app's player, and is the clock: what is
 * drawn is the picture for the sound that is heard at that moment. */
#include "capk.h"
#include "clips.h"
#include "../music/player.h"
#include <GLES3/gl3.h>
#include <android/keycodes.h>
#include <android/window.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { LIST, PLAYER };                  /* screens */

static struct {                         /* survives a restart: see capk_keep */
    int screen;
    float y;                            /* the list, scrolled, in pixels */
    int64_t ms;                         /* the video, and where in it */
    char path[PATH];                    /* "": one that another app had opened here */
} kept;

#define STATE 1                         /* its layout */
#define PLACES 200
static struct {                         /* from one time to the next, in a file */
    int version, sort, fill;
    int next;                           /* the place to write over next */
    struct { uint64_t of; int64_t ms; } place[PLACES];      /* where videos were left; of: their path, hashed */
} state = { .version = STATE, .sort = BY_DATE };

static capk_app *app;
static capk_font *font, *bold;          /* NULL: the 5x7 font */
static int allowed;                     /* may read the phone's videos */
static float fling;                     /* of the list, pixels a second */

/* the video that is open */
static capk_video *video;               /* NULL: none */
static int file = -1;                   /* it */
static char title[256];
static capk_video_info about;           /* all 0 until it is known */
static int first;                       /* its picture is there, since the opening or the last seek */
static int failures;                    /* times that it stopped, near failed_at */
static int64_t failed_at;               /* us */
static int id;                          /* the player's, another for each opening */
static int sound;                       /* the player has its sound */
static int sound_over;                  /* all of which was heard */
static int playing;                     /* it is to play: it does once first is set */
static int over;                        /* it was played to its end */

static int64_t pos;                     /* us: where it is held, or was last drawn */
static int running;                     /* the clock */
static int ticking;                     /* it has the time from the sound, or goes without */
static int64_t tick_ns, tick_us, try_ns;    /* it was at tick_us at tick_ns; when it last looked */

static int shown;                       /* the buttons */
static int64_t hide_at;                 /* ns */
static float moving = -1;               /* 0..1: where a finger holds the seek bar */
static int waiting;                     /* for the picture of a seek made by the finger */

#define STAY 3500000000                 /* ns that the buttons stay */

/* ------------------------------------------------------------------ places */

static uint64_t hash(const char *s)     /* FNV-1a */
{
    uint64_t h = 14695981039346656037u;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211u;
    return h;
}

static int place_of(const char *path)
{
    uint64_t h = hash(path);
    for (int i = 0; i < PLACES; i++) if (state.place[i].ms > 0 && state.place[i].of == h) return i;
    return -1;
}

static void save_state(void) { capk_save(app, "video.state", &state, sizeof state); }

static void save_place(void)
{
    int64_t ms = pos / 1000;
    if (!video || !about.w) return;
    kept.ms = ms;
    if (!*kept.path) return;
    int i = place_of(kept.path);
    if (over || ms < 5000 || (about.ms && ms > about.ms - 5000)) {     /* not begun, or seen */
        if (i < 0) return;
        state.place[i].ms = 0;
    } else {
        if (i < 0) { i = state.next; state.next = (i + 1) % PLACES; }
        state.place[i].of = hash(kept.path);
        state.place[i].ms = ms;
    }
    save_state();
}

/* ------------------------------------------------------------------ playing */

static void show(capk_app *a, int screen);
static void start(int64_t ms);

static void awake(int on)
{
    if (!app->activity) return;
    ANativeActivity_setWindowFlags(app->activity, on ? AWINDOW_FLAG_KEEP_SCREEN_ON : 0, on ? 0 : AWINDOW_FLAG_KEEP_SCREEN_ON);
}

static void show_buttons(int on)
{
    shown = on;
    hide_at = capk_now_ns() + STAY;
    capk_redraw(app);
}

/* a descriptor of its own for the sound: the two read the file at once, from places of their own */
static int open_again(void)
{
    char name[40];
    snprintf(name, sizeof name, "/proc/self/fd/%d", file);
    int fd = open(name, O_RDONLY | O_CLOEXEC);
    return fd >= 0 ? fd : fcntl(file, F_DUPFD_CLOEXEC, 0);
}

static void run_clock(int on)
{
    running = on;
    ticking = 0;
    tick_ns = capk_now_ns();
    awake(on);
    capk_animate(app, on || fling != 0);
    capk_redraw(app);
}

/* sound and picture are ready, and it is to play */
static void go(void)
{
    if (sound && player_run(app, 1)) {
        capk_toast(app, "The phone gives no sound output now");
        sound = 0;
    }
    run_clock(1);
}

static void hold(void)
{
    if (playing) LOGI("video: held at %lld ms", (long long)(pos / 1000));
    playing = 0;
    player_run(app, 0);
    if (running) capk_audio_focus(app, 0);
    run_clock(0);
    save_place();
}

/* to ms, exact or (for a finger on the seek bar) near it; it goes on when the picture is there */
static void seek(int64_t ms, int exact)
{
    if (!video) return;
    if (about.ms && ms > about.ms - 100) ms = about.ms - 100;
    if (ms < 0) ms = 0;
    over = sound_over = 0;
    first = 0;
    pos = ms * 1000;
    if (running) run_clock(0);
    player_run(app, 0);
    capk_video_seek(video, ms, exact);
    if (exact) {
        LOGI("video: to %lld ms", (long long)ms);
        if (sound) player_play(app, open_again(), id, ms, 0);
    }
    waiting = 1;
    capk_redraw(app);
}

static void play(void)
{
    if (!video) return;
    if (capk_audio_focus(app, 1) && sound) {
        capk_toast(app, "The phone lets nothing play now");
        return;
    }
    LOGI("video: playing at %lld ms", (long long)(pos / 1000));
    playing = 1;
    if (over) seek(0, 1);
    else if (first) go();
    show_buttons(shown);
}

static void toggle(void)
{
    if (playing) hold(); else play();
}

static void close_video(void)
{
    if (!video) return;
    hold();
    player_stop();
    capk_video_close(video);
    video = NULL;
    if (file >= 0) close(file);
    file = -1;
    sound = first = 0;
    memset(&about, 0, sizeof about);
}

static void on_video(capk_app *a, void *user, int what)
{
    (void)user;
    if (what == CAPK_VIDEO_READY) {
        about = *capk_video_about(video);
        sound = about.sound;
        if (sound) player_play(a, open_again(), ++id, pos / 1000, 0);
    } else if (what == CAPK_VIDEO_FRAME) {
        if (!waiting) LOGI("video: the first picture");
        first = 1;
        waiting = 0;
        if (playing && !running && moving < 0) go();
    } else if (about.w && (failures = llabs(pos - failed_at) < 3000000 ? failures + 1 : 1) < 3) {
        /* Android took its codec, say, for another app; or the file is broken there */
        LOGI("video: opened again at %lld ms", (long long)(pos / 1000));
        failed_at = pos;
        capk_video_close(video);
        first = 0;
        player_run(a, 0);
        run_clock(0);
        start(pos / 1000);
    } else {
        char say[300];
        LOGE("video: %s does not play", title);
        snprintf(say, sizeof say, "%.150s does not play", title);
        capk_toast(a, say);
        about.w = 0;                            /* no place to keep */
        show(a, LIST);
    }
    capk_redraw(a);
}

/* open file's pictures at ms */
static void start(int64_t ms)
{
    pos = ms * 1000;
    over = sound_over = 0;
    waiting = 0;
    video = capk_video_open(app, open_again(), ms, on_video, NULL);
    if (!video) { capk_toast(app, "There is no memory for it"); show(app, LIST); }
}

/* play the video in fd, which is at path ("": another app's), from ms on, or hold it there */
static void open_video(int fd, const char *path, const char *name, int64_t ms, int on)
{
    close_video();
    file = fd;
    failures = 0;
    snprintf(title, sizeof title, "%s", name);
    if (path != kept.path) snprintf(kept.path, sizeof kept.path, "%s", path);
    kept.ms = ms;
    LOGI("video: %s from %lld ms", name, (long long)ms);
    start(ms);
    if (!video) return;
    show(app, PLAYER);
    if (on) play();
    show_buttons(!on);
}

static void open_clip(clip *c)
{
    int fd = open(c->path, O_RDONLY | O_CLOEXEC), i = place_of(c->path);
    if (fd < 0) {
        LOGE("video: %s does not open: %s", c->path, strerror(errno));
        capk_toast(app, "That file could not be opened");
        return;
    }
    open_video(fd, c->path, c->name, i < 0 ? 0 : state.place[i].ms, 1);
}

/* Where the video is at time t, in us. Between looks at the sound the clock runs by itself, as the
   sound goes out in pieces; what it is off by then, it makes up for bit by bit. */
static int64_t position(int64_t t)
{
    if (!running) return pos;
    if (sound && t - try_ns > 50000000) {
        player_state st;
        try_ns = t;
        player_now(&st);
        int late = capk_audio_latency();
        int64_t heard = (st.ms - late) * 1000;
        if (st.lost) {                          /* the sound goes out at another rate: start it again there */
            LOGI("video: the sound's rate changed");
            player_play(app, open_again(), id, pos / 1000, 1);
            ticking = 0;
            tick_ns = t;
        } else if (st.failed) {
            LOGE("video: its sound does not play");
            sound = 0;
        } else if (st.done) {
            sound_over = 1;                     /* the pictures may go on for longer */
            if (!ticking) { ticking = 1; tick_ns = t; tick_us = pos; }
        } else if (!ticking) {
            /* until the first of it is heard, the first picture stays */
            if (st.about.rate && late && heard >= pos) {
                ticking = 1;
                tick_ns = t;
                tick_us = pos;
                LOGI("video: in step at %lld ms, the sound takes %d ms", (long long)(pos / 1000), late);
            } else if (t - tick_ns > 2000000000) {
                LOGE("video: the sound does not start");
                ticking = 1;
                tick_ns = t;
                tick_us = pos;
            }
        } else if (late && st.about.rate) {
            int64_t off = heard - (tick_us + (t - tick_ns) / 1000);
            if (off > 250000 || off < -250000) LOGI("video: %lld ms out of step", (long long)(off / 1000));
            tick_us += off > 250000 || off < -250000 ? off : off / 8;
        }
    }
    if (!sound && !ticking) { ticking = 1; tick_ns = t; tick_us = pos; }
    if (!ticking) return pos;
    int64_t at = tick_us + (t - tick_ns) / 1000;
    if (at < pos && pos - at < 100000) at = pos;        /* not back for a correction */
    if (about.ms && at > about.ms * 1000) at = about.ms * 1000;
    return at;
}

/* ------------------------------------------------------------------ boxes */

typedef struct { uint32_t bg, bar, key, ink, dim, accent, on_accent; } palette;
static const palette light = {
    RGB(245, 248, 248), RGB(228, 237, 238), RGB(208, 222, 224), RGB(18, 36, 42), RGB(96, 116, 122), RGB(0, 112, 122), RGB(255, 255, 255),
};
static const palette dark = {
    RGB(12, 18, 21), RGB(22, 32, 37), RGB(38, 54, 60), RGB(226, 238, 240), RGB(130, 152, 158), RGB(255, 205, 96), RGB(40, 26, 0),
};
#define SHADE 0xa0000000u               /* black over the picture; colors are premultiplied */
#define WHITE RGB(255, 255, 255)
#define GOLD RGB(255, 205, 96)

static int scale(capk_app *a) { return capk_dp(a, 2); }
static int px_big(capk_app *a) { return capk_dp(a, 15); }
static int px_small(capk_app *a) { return capk_dp(a, 12); }

enum { BACK10, PLAY, ON10, KEYS };

typedef struct {
    capk_box bar, theme, allow, tabs, rows;                 /* the list */
    int across, cell_w, cell_h, pic_h, gap, x0;
    capk_box top, back, low, seek, track, fill, turn, keys; /* the player; track: the line in seek */
} layout;

static layout lay(capk_app *a)
{
    layout L;
    capk_box S = capk_safe(a);
    int m = capk_dp(a, 12), bh = capk_dp(a, 56), low = S.y + S.h;
    memset(&L, 0, sizeof L);
    L.bar = (capk_box){ 0, 0, a->width, S.y + bh };
    L.theme = capk_theme_box(a, scale(a), bh, capk_dp(a, 8), capk_dp(a, 8));
    L.tabs = (capk_box){ S.x + m, S.y + bh, S.w - 2 * m, capk_dp(a, 44) };
    L.rows = (capk_box){ 0, L.tabs.y + L.tabs.h, a->width, a->height - L.tabs.y - L.tabs.h };
    L.allow = (capk_box){ S.x + S.w / 4, S.y + S.h / 2, S.w / 2, bh };
    L.gap = m;
    L.across = S.w / capk_dp(a, 180);
    if (L.across < 2) L.across = 2;
    L.cell_w = (S.w - m * (L.across + 1)) / L.across;
    L.pic_h = L.cell_w * 9 / 16;
    L.cell_h = L.pic_h + capk_dp(a, 46);
    L.x0 = S.x + m;

    int kh = capk_dp(a, 40), s = capk_dp(a, 8), u = capk_dp(a, 72);
    L.top = (capk_box){ 0, 0, a->width, S.y + bh };
    L.back = (capk_box){ S.x + s, S.y + s, capk_dp(a, 72), kh };
    L.turn = (capk_box){ S.x + S.w - s - capk_dp(a, 72), low - s - kh, capk_dp(a, 72), kh };
    L.fill = (capk_box){ L.turn.x - s - capk_dp(a, 72), L.turn.y, capk_dp(a, 72), kh };
    L.seek = (capk_box){ S.x + s, L.turn.y - capk_dp(a, 44), S.w - 2 * s, capk_dp(a, 44) };
    L.track = (capk_box){ L.seek.x + s, L.seek.y + capk_dp(a, 22), L.seek.w - 2 * s, capk_dp(a, 4) };
    L.low = (capk_box){ 0, L.seek.y, a->width, a->height - L.seek.y };
    L.keys = (capk_box){ a->width / 2 - u * 3 / 2 - s, a->height / 2 - u / 2, 3 * u + 2 * s, u };
    return L;
}

static capk_box cell(const layout *L, int i)
{
    return (capk_box){ L->x0 + i % L->across * (L->cell_w + L->gap), L->rows.y + i / L->across * (L->cell_h + L->gap) - (int)kept.y, L->cell_w, L->cell_h };
}

static void clamp(capk_app *a, const layout *L)
{
    int rows = (nlist + L->across - 1) / L->across;
    float most = (float)(rows * (L->cell_h + L->gap) + a->height - capk_bottom(a) - L->rows.h);
    if (kept.y > most) kept.y = most;
    if (kept.y < 0) kept.y = 0;
}

static capk_box tab(const layout *L, capk_app *a, int i) { return capk_inset(capk_cell(L->tabs, i, 2, capk_dp(a, 6)), capk_dp(a, 4)); }

/* where a w x h picture goes in b, as big as fits, or (fill) so that none of b is left */
static capk_box fit(capk_box b, int w, int h, int fill)
{
    if (w < 1 || h < 1) return b;
    int high = (int64_t)b.w * h > (int64_t)b.h * w;     /* at b's width it is higher than b */
    int W = high != fill ? (int)((int64_t)b.h * w / h) : b.w, H = high != fill ? b.h : (int)((int64_t)b.w * h / w);
    return (capk_box){ b.x + (b.w - W) / 2, b.y + (b.h - H) / 2, W, H };
}

/* ------------------------------------------------------------------ drawing */

static const char *clock_text(char *d, size_t n, int64_t ms)
{
    int s = (int)(ms / 1000);
    if (s < 3600) snprintf(d, n, "%d:%02d", s / 60, s % 60);
    else snprintf(d, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    return d;
}

static const char *kind_text(const capk_video_info *f)
{
    static const char *const names[][2] = { { "avc", "H.264" }, { "hevc", "H.265" }, { "x-vnd.on2.vp9", "VP9" }, { "x-vnd.on2.vp8", "VP8" },
        { "av01", "AV1" }, { "mp4v-es", "MPEG-4" }, { "3gpp", "H.263" }, { "mpeg2", "MPEG-2" }, { "dolby-vision", "Dolby Vision" } };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) if (!strcmp(f->codec, names[i][0])) return names[i][1];
    return f->codec;
}

static void triangle(capk_canvas *c, int x, int y, int w, int h, int left, uint32_t color)
{
    for (int i = 0; i < h; i++) {
        int d = i < h / 2 ? i : h - 1 - i, n = (2 * d + 1) * w / h;
        capk_rect(c, left ? x + w - n : x, y + i, n, 1, color);
    }
}

static void fit_button(capk_canvas *c, capk_app *a, capk_box b, uint32_t bg, uint32_t fg, const char *s)
{
    capk_button(c, b, capk_text_fit(scale(a), 1, b.w - capk_dp(a, 6), s), bg, fg, s);
}

static void draw_cell(capk_canvas *c, capk_app *a, const layout *L, int i, const palette *p)
{
    clip *v = list[i];
    capk_box b = cell(L, i), S = capk_safe(a), seen = b;
    int d = capk_dp(a, 4), px = px_small(a);
    char t[80], len[16];
    if (seen.y < L->rows.y) { seen.h -= L->rows.y - seen.y; seen.y = L->rows.y; }
    if (seen.y + seen.h > S.y + S.h) seen.h = S.y + S.h - seen.y;
    if (seen.h > 0) capk_button(c, seen, 1, p->bg, p->bg, v->name);         /* a button, to the tests */
    clips_show(v, L->cell_w);
    capk_rect(c, b.x, b.y, b.w, L->pic_h, p->bar);
    if (v->still.px) {
        capk_box q = fit((capk_box){ b.x, b.y, b.w, L->pic_h }, v->still.w, v->still.h, 0);
        capk_image_draw(c, &v->still, q.x, q.y, q.w, q.h);
    } else {
        int h = L->pic_h / 3;
        triangle(c, b.x + (b.w - h) / 2, b.y + h, h, h, 0, p->key);
    }
    int at = place_of(v->path);
    if (v->about.ms) {
        clock_text(len, sizeof len, v->about.ms);
        int w = capk_font_width(font, px, len), h = capk_font_line(font, px);
        capk_rect(c, b.x + b.w - w - 3 * d, b.y + L->pic_h - h - 2 * d, w + 2 * d, h + d, RGB(0, 0, 0));
        capk_font_text(c, font, b.x + b.w - w - 2 * d, b.y + L->pic_h - h - d - d / 2, px, WHITE, len);
        if (at >= 0) {                          /* how much was seen */
            capk_rect(c, b.x, b.y + L->pic_h - d / 2, b.w, d, p->key);
            capk_rect(c, b.x, b.y + L->pic_h - d / 2, (int)(b.w * state.place[at].ms / v->about.ms), d, p->accent);
        }
    }
    int y = b.y + L->pic_h + d;
    capk_font_cut(c, font, b.x, y, b.w, px_big(a), v->state == BAD ? p->dim : p->ink, v->name);
    if (v->about.w) snprintf(t, sizeof t, "%dx%d  %s", v->about.w, v->about.h, kind_text(&v->about));
    else snprintf(t, sizeof t, "%.1f MB", (double)v->size / 1e6);
    capk_font_cut(c, font, b.x, y + capk_font_line(font, px_big(a)), b.w, px, p->dim, t);
}

static void draw_list(capk_canvas *c, capk_app *a, const palette *p)
{
    static const char *const tabs[] = { "NEWEST", "NAME" };
    layout L = lay(a);
    capk_box S = capk_safe(a);
    int m = L.gap, px = capk_dp(a, 18);
    char text[80];
    capk_clear(c, p->bg);
    if (fling != 0) {
        kept.y -= fling * a->dt;
        fling *= expf(-a->dt * 2.5f);
        if (fabsf(fling) < (float)capk_dp(a, 30)) { fling = 0; capk_animate(a, 0); }
        capk_redraw(a);
    }
    clamp(a, &L);
    int line = L.cell_h + L.gap, from = (int)kept.y / line * L.across;
    for (int i = from; i < nlist && cell(&L, i).y < a->height; i++) draw_cell(c, a, &L, i, p);
    int rows = (nlist + L.across - 1) / L.across, all = rows * line;
    if (all > L.rows.h) {                       /* how far down this is */
        int h = (int)((int64_t)L.rows.h * L.rows.h / all), least = capk_dp(a, 24);
        if (h < least) h = least;
        capk_rect(c, S.x + S.w - capk_dp(a, 4), L.rows.y + (int)(kept.y / (float)(all - L.rows.h) * (float)(L.rows.h - h)), capk_dp(a, 3), h, p->key);
    }
    capk_rect(c, 0, 0, a->width, L.rows.y, p->bg);
    capk_rect(c, L.bar.x, L.bar.y, L.bar.w, L.bar.h, p->bar);
    if (nlist || (allowed && !clips_scanning())) snprintf(text, sizeof text, "%d video%s", nlist, nlist == 1 ? "" : "s");
    else snprintf(text, sizeof text, "Videos");
    capk_font_cut(c, bold, S.x + m, S.y + (L.bar.h - S.y - capk_font_line(bold, px)) / 2, L.theme.x - S.x - 2 * m, px, p->ink, text);
    capk_theme_button(c, a, L.theme, scale(a), p->key, p->ink);
    capk_box say = { S.x + 2 * m, L.allow.y - capk_dp(a, 96), S.w - 4 * m, capk_dp(a, 90) };
    if (nlist) {
        for (int i = 0; i < 2; i++) fit_button(c, a, tab(&L, a, i), state.sort == i ? p->accent : p->key, state.sort == i ? p->on_accent : p->ink, tabs[i]);
    } else if (!allowed) {
        capk_font_wrap(c, font, say, px_big(a), p->dim, "To list the videos on this phone, the app needs the permission to read them.", NULL, NULL);
        fit_button(c, a, L.allow, p->accent, p->on_accent, "ALLOW");
    } else if (!clips_scanning()) {
        capk_font_wrap(c, font, say, px_big(a), p->dim, "There are no videos on this phone yet. Those in its shared storage show up here.", NULL, NULL);
    }
}

static void draw_key(capk_canvas *c, capk_app *a, capk_box b, int what)
{
    static const char *const labels[KEYS] = { "-10", "PLAY", "+10" };
    int cx = b.x + b.w / 2, cy = b.y + b.h / 2, u = b.h * (what == PLAY ? 45 : 36) / 100, h = u * 7 / 10, w = h * 9 / 10;
    capk__ui_note(b, what == PLAY && playing ? "PAUSE" : labels[what]);
    capk_circle(c, cx, cy, u, SHADE);
    if (what != PLAY) {
        capk_text_center(c, (capk_box){ cx - u, cy - u, 2 * u, 2 * u }, capk_text_fit(scale(a), 1, 2 * u, "-10"), WHITE, labels[what]);
    } else if (playing) {
        capk_rect(c, cx - w / 2, cy - h / 2, w * 2 / 5, h, WHITE);
        capk_rect(c, cx + w / 2 - w * 2 / 5, cy - h / 2, w * 2 / 5, h, WHITE);
    } else {
        triangle(c, cx - w / 2 + w / 8, cy - h / 2, w, h, 0, WHITE);
    }
}

static int64_t drawn_ms;                        /* the time under the seek bar */

static void draw_buttons(capk_canvas *c, capk_app *a)
{
    layout L = lay(a);
    char text[120], t[16];
    int px = capk_dp(a, 16), m = capk_dp(a, 12), x = L.back.x + L.back.w + m;
    drawn_ms = pos / 1000;
    if (!shown) return;
    capk_rect(c, L.top.x, L.top.y, L.top.w, L.top.h, SHADE);
    capk_rect(c, L.low.x, L.low.y, L.low.w, L.low.h, SHADE);
    uint32_t key = RGB(52, 60, 64);
    fit_button(c, a, L.back, key, WHITE, "LIST");
    fit_button(c, a, L.fill, state.fill ? GOLD : key, state.fill ? RGB(0, 0, 0) : WHITE, "FILL");
    fit_button(c, a, L.turn, key, WHITE, "TURN");
    int lines = capk_font_line(bold, px) + capk_font_line(font, px_small(a)), y = L.back.y + (L.back.h - lines) / 2, w = capk_safe(a).x + capk_safe(a).w - m - x;
    capk_font_cut(c, bold, x, y, w, px, WHITE, title);
    if (about.w) {
        int n = snprintf(text, sizeof text, "%dx%d  %s", about.w, about.h, kind_text(&about));
        if (about.fps) snprintf(text + n, sizeof text - (size_t)n, "  %d fps", about.fps);
        capk_font_cut(c, font, x, y + capk_font_line(bold, px), w, px_small(a), RGB(190, 200, 204), text);
    }
    if (about.ms) {
        float f = moving >= 0 ? moving : (float)drawn_ms / (float)about.ms;
        int at = L.track.x + (int)(f * (float)L.track.w);
        capk_rect(c, L.track.x, L.track.y, L.track.w, L.track.h, RGB(110, 120, 124));
        capk_rect(c, L.track.x, L.track.y, at - L.track.x, L.track.h, GOLD);
        capk_circle(c, at, L.track.y + L.track.h / 2, capk_dp(a, moving >= 0 ? 11 : 8), GOLD);
    }
    int n = snprintf(text, sizeof text, "%s", clock_text(t, sizeof t, drawn_ms));
    if (about.ms) snprintf(text + n, sizeof text - (size_t)n, " / %s", clock_text(t, sizeof t, about.ms));
    px = capk_dp(a, 14);
    capk_font_text(c, font, L.track.x, L.fill.y + (L.fill.h - capk_font_line(font, px)) / 2, px, WHITE, text);
    if (moving < 0) for (int i = 0; i < KEYS; i++) draw_key(c, a, capk_cell(L.keys, i, KEYS, capk_dp(a, 8)), i);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    if (kept.screen == PLAYER) draw_buttons(c, a);
    else draw_list(c, a, a->dark ? &dark : &light);
}

/* under what app_draw draws; at each vsync while the clock runs */
static void scene(capk_app *a, int fresh)
{
    (void)fresh;
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (kept.screen != PLAYER || !video) return;
    /* what is drawn now is seen about a frame later */
    if (moving < 0) pos = position(a->frame_ns + 16000000);
    capk_video_draw(video, fit((capk_box){ 0, 0, a->width, a->height }, about.w, about.h, state.fill), pos);
    if (!running) return;
    int tick = about.ms > 60000 ? 1000 : 250;           /* drawing the buttons may take longer than a frame */
    if (capk_video_ended(video) && ticking && (sound ? sound_over : pos >= about.ms * 1000)) {
        LOGI("video: the end");
        over = 1;
        hold();
        show_buttons(1);
    } else if (shown && moving < 0 && capk_now_ns() > hide_at) {
        show_buttons(0);
    } else if (shown && pos / 1000 / tick != drawn_ms / tick) {
        capk_redraw(a);
    }
}

/* ------------------------------------------------------------------ input */

static void show(capk_app *a, int screen)
{
    if (screen == LIST) close_video();
    kept.screen = screen;
    fling = 0;
    moving = -1;
    capk_orientation(a, CAPK_AS_HELD);
    capk_fullscreen(a, screen == PLAYER);
    capk_animate(a, running);
    capk_redraw(a);
}

static const char *permission(capk_app *a)
{
    return a->activity->sdkVersion >= 33 ? "android.permission.READ_MEDIA_VIDEO" : "android.permission.READ_EXTERNAL_STORAGE";
}

static void jump(int ms) { seek(pos / 1000 + ms, 1); }

/* 1 if there is a button there */
static int press_player(capk_app *a, const layout *L, float x, float y)
{
    if (capk_inside(L->back, x, y)) { show(a, LIST); return 1; }
    if (capk_inside(L->fill, x, y)) {
        state.fill = !state.fill;
        LOGI("video: fill %d", state.fill);
        save_state();
    } else if (capk_inside(L->turn, x, y)) {    /* from how it is now to the other */
        capk_orientation(a, a->width > a->height ? CAPK_UPRIGHT : CAPK_LYING);
    } else {
        int i = 0;
        while (i < KEYS && !capk_inside(capk_cell(L->keys, i, KEYS, capk_dp(a, 8)), x, y)) i++;
        if (i == KEYS) return capk_inside(L->top, x, y) || capk_inside(L->low, x, y);
        if (i == PLAY) toggle(); else jump(i == BACK10 ? -10000 : 10000);
    }
    return 1;
}

static void touch_player(capk_app *a, const AInputEvent *e, int what, float x, float y)
{
    static int64_t last;                        /* a tap on the picture, and where */
    static float last_x;
    layout L = lay(a);
    if (what == AMOTION_EVENT_ACTION_DOWN) {
        int64_t t = AMotionEvent_getEventTime(e);
        int third = x < (float)a->width / 3 ? -1 : x > (float)a->width * 2 / 3 ? 1 : 0;
        if (shown && about.ms && capk_inside(L.seek, x, y)) {
            moving = 0;                         /* set below */
            first = 1;
            if (running) { run_clock(0); player_run(a, 0); }
            capk_animate(a, 1);                 /* pictures come on from the one that a seek starts with */
        } else if (shown && press_player(a, &L, x, y)) {
            if (kept.screen == PLAYER) show_buttons(1);
            last = 0;
        } else {
            int twice = third && t - last < 300000000 && fabsf(x - last_x) < (float)a->width / 6;
            if (twice) jump(third * 10000);     /* and the buttons are as before the two taps */
            show_buttons(!shown);
            last = t;
            last_x = x;
        }
    }
    if (moving < 0) return;
    if (what == AMOTION_EVENT_ACTION_UP || what == AMOTION_EVENT_ACTION_CANCEL) {
        int64_t to = (int64_t)((double)moving * (double)about.ms);
        moving = -1;
        capk_animate(a, 0);
        seek(to, 1);
        show_buttons(1);
        return;
    }
    float f = (x - (float)L.track.x) / (float)L.track.w;
    moving = f < 0 ? 0 : f > 1 ? 1 : f;
    int64_t to = (int64_t)((double)moving * (double)about.ms);
    if (first) seek(to, 0);                     /* one after another, so that each is seen */
    pos = to * 1000;
    capk_redraw(a);
}

static void touch_list(capk_app *a, const AInputEvent *e, int what, float x, float y)
{
    static int on, moved;                       /* on the rows; it scrolls */
    static float y0, last, speed;
    static int64_t lt;
    int64_t t = AMotionEvent_getEventTime(e);
    layout L = lay(a);
    switch (what) {
    case AMOTION_EVENT_ACTION_SCROLL:
        kept.y -= AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0) * (float)capk_dp(a, 80);
        break;
    case AMOTION_EVENT_ACTION_DOWN:
        moved = fling != 0;                     /* a finger that stops the list picks nothing */
        fling = speed = 0;
        capk_animate(a, 0);
        y0 = last = y;
        lt = t;
        on = nlist && capk_inside(L.rows, x, y);
        if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
        else if (!nlist && !allowed && capk_inside(L.allow, x, y)) capk_permission(a, permission(a), 1);
        for (int i = 0; i < 2 && nlist && !on; i++) if (capk_inside(tab(&L, a, i), x, y)) {
            state.sort = i;
            kept.y = 0;
            clips_sort(i);
            LOGI("video: by %s", i == BY_DATE ? "date" : "name");
            save_state();
        }
        break;
    case AMOTION_EVENT_ACTION_MOVE:
        if (!on || (!moved && fabsf(y - y0) < (float)capk_dp(a, 8))) return;
        if (moved && t > lt) speed = speed * 0.4f + (y - last) / ((float)(t - lt) / 1e9f) * 0.6f;
        if (moved) kept.y -= y - last;
        moved = 1;
        last = y;
        lt = t;
        break;
    case AMOTION_EVENT_ACTION_UP:
        if (on && !moved) {
            for (int i = 0; i < nlist; i++) if (capk_inside(cell(&L, i), x, y)) { open_clip(list[i]); break; }
        } else if (on && t - lt < 80000000 && fabsf(speed) > (float)capk_dp(a, 200)) {
            fling = speed;
            capk_animate(a, 1);
        }
        on = 0;
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        on = 0;
        break;
    }
    capk_redraw(a);
}

static int key(capk_app *a, const AInputEvent *e)
{
    int code = AKeyEvent_getKeyCode(e), down = AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN;
    if (kept.screen != PLAYER) return 0;
    if (code == AKEYCODE_BACK) { if (!down) show(a, LIST); return 1; }
    /* a keyboard's keys, and those of a headset */
    if (code == AKEYCODE_SPACE || code == AKEYCODE_MEDIA_PLAY_PAUSE || code == AKEYCODE_HEADSETHOOK) { if (down) toggle(); }
    else if (code == AKEYCODE_MEDIA_PLAY) { if (down && !playing) play(); }
    else if (code == AKEYCODE_MEDIA_PAUSE || code == AKEYCODE_MEDIA_STOP) { if (down && playing) hold(); }
    else if (code == AKEYCODE_DPAD_RIGHT) { if (down) jump(10000); }
    else if (code == AKEYCODE_DPAD_LEFT) { if (down) jump(-10000); }
    else return 0;
    if (down) show_buttons(1);
    return 1;
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) return key(a, e);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int what = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    if (kept.screen == PLAYER) touch_player(a, e, what, x, y);
    else touch_list(a, e, what, x, y);
    return 1;
}

/* ------------------------------------------------------------------ starting */

static void on_clips(capk_app *a) { if (kept.screen == LIST) capk_redraw(a); }

static void on_life(int resumed)
{
    if (!resumed) {
        hold();
        shown = 1;                              /* to go on with, later */
        return;
    }
    if (!app->activity) return;
    capk_fullscreen(app, kept.screen == PLAYER);
    allowed = capk_permission(app, permission(app), 0);
    LOGI("video: %s", allowed ? "may read the videos" : "no permission to read the videos");
    clips_scan(app, on_clips);                  /* without it, Android may still let it see some */
    capk_redraw(app);
}

void app_init(capk_app *a)
{
    static int once;
    char name[256];
    app = a;
    if (!once) {                                /* once per process; activities come and go */
        once = 1;
        font = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        if (!bold) bold = font;
        if (capk_load_into(a, "video.state", &state, sizeof state) && state.version != STATE) memset(&state, 0, sizeof state);
        state.version = STATE;
        if (state.sort != BY_NAME) state.sort = BY_DATE;
        if (state.next < 0 || state.next >= PLACES) state.next = 0;
        clips_sort(state.sort);
    }
    if (capk_gl(a, scene)) capk_toast(a, "This phone's GPU cannot draw videos");
    capk_on_lifecycle(on_life);
    close_video();                              /* an earlier activity's */
    memset(&kept, 0, sizeof kept);
    int restored = capk_keep(a, &kept, sizeof kept);
    kept.path[sizeof kept.path - 1] = 0;
    if (restored && kept.screen != PLAYER) return;
    int given = !restored || !*kept.path, fd;
    if (given) {
        fd = capk_opened_file(a, name, sizeof name);
        if (fd == -2) capk_toast(a, "That file could not be opened");
        if (fd >= 0) LOGI("video: given %s", name);
    } else {
        const char *slash = strrchr(kept.path, '/');
        snprintf(name, sizeof name, "%.255s", slash ? slash + 1 : kept.path);
        fd = open(kept.path, O_RDONLY | O_CLOEXEC);
    }
    kept.screen = LIST;
    if (fd < 0) return;
    char *dot = strrchr(name, '.');
    if (dot && dot > name) *dot = 0;
    open_video(fd, given ? "" : kept.path, name, kept.ms, !restored);
}
