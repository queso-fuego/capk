/* noise: white, pink and brown noise, rain, waves, a stream, wind and a fan, to fall asleep to. Each has a
 * slider, so they can be mixed. A sleep timer makes it ever quieter for its last minutes, then stops it.
 * It plays on with the screen off and the app closed (capk_media). sounds.c makes the sound. */
#include "capk.h"
#include "sounds.h"
#include "../music/controls.h"
#include <android/keycodes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define SEC 1000000000ll
#define FADE (5 * 60)                   /* s: the end of the sleep timer, when it gets quieter */
#define PATIENCE (10 * 60)              /* s: held for longer, the sleep timer starts anew */

static const char *const NAME[SOUNDS] = { "WHITE", "PINK", "BROWN", "RAIN", "WAVES", "STREAM", "WIND", "FAN" };
static const char *const name[SOUNDS] = { "White", "Pink", "Brown", "Rain", "Waves", "Stream", "Wind", "Fan" };

#define TIMERS 7
static const struct { int minutes; const char *label, *said; } timers[TIMERS] = {
    { 0, "OFF", "until you stop it" }, { 15, "15M", "for 15 minutes" }, { 30, "30M", "for 30 minutes" },
    { 60, "1H", "for 1 hour" }, { 120, "2H", "for 2 hours" }, { 240, "4H", "for 4 hours" }, { 480, "8H", "for 8 hours" },
};

#define STATE 1                         /* its layout */
static struct saved {                   /* from one time to the next, in a file */
    int32_t version, timer;             /* timer: which of timers */
    float level[SOUNDS];                /* 0..1 */
    int32_t on[SOUNDS];
} state = { .version = STATE, .timer = 3, .level = { 0.5f, 0.5f, 0.7f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f }, .on = { [BROWN] = 1 } };

static capk_app *app;
static capk_font *sans, *bold;          /* NULL: the 5x7 font */
static int playing, streaming;          /* streaming: the stream is open, also for a moment after it plays */
static int64_t ends;                    /* while it plays: when the timer stops it (capk_now_ns); 0: never */
static int64_t left;                    /* while it is held: what was left of the timer, ns; 0: all of it */
static time_t held_at;
static int sliding = -1;                /* the slider a finger is on */
static capk_timer tick, closing;

/* ------------------------------------------------------------------ the sound */

/* from the main thread to the audio thread */
static struct { int32_t level[SOUNDS], on, quiet; int64_t ends; } ctl;     /* level: of 1000 */

static sounds made;                     /* the audio thread's */

static void fill(void *user, float *out, int frames, int channels, int rate)
{
    (void)user;
    float level[SOUNDS], master = GET(&ctl.on) ? 1 : 0;
    for (int i = 0; i < SOUNDS; i++) level[i] = (float)GET(&ctl.level[i]) / 1000;
    int64_t end = GET(&ctl.ends);
    if (end) {
        float rest = (float)(end - capk_now_ns()) / (float)(FADE * SEC);
        if (rest < 1) master *= rest > 0 ? rest * rest : 0;
    }
    if (GET(&ctl.quiet)) master *= 0.2f;
    sounds_fill(&made, level, master, out, frames, channels, rate);
}

static void tell_levels(void)
{
    for (int i = 0; i < SOUNDS; i++) PUT(&ctl.level[i], state.on[i] ? (int32_t)(state.level[i] * 1000) : 0);
}

/* ------------------------------------------------------------------ playing */

static void save_state(void) { capk_save(app, "noise.state", &state, sizeof state); }

static int any_on(void)
{
    for (int i = 0; i < SOUNDS; i++) if (state.on[i]) return 1;
    return 0;
}

static int64_t whole(void) { return (int64_t)timers[state.timer].minutes * 60 * SEC; }

/* ns until the timer stops it; only if there is a timer */
static int64_t rest(void)
{
    int64_t n = playing ? ends - capk_now_ns() : left ? left : whole();
    return n < 0 ? 0 : n > whole() ? whole() : n;
}

/* the same in seconds, a begun one whole; 0: no timer */
static int rest_secs(void) { return whole() ? (int)((rest() + SEC - 1) / SEC) : 0; }

/* the status bar icon: three waves, white on clear */
static const capk_canvas *status_icon(void)
{
    static uint32_t px[48 * 48];
    static capk_canvas c = { px, 48, 48, 48 };
    static const int up[] = { 0, 3, 5, 3, 0, -3, -5, -3 };
    for (int row = 0; row < 3; row++)
        for (int i = 0; i < 8; i++)
            capk_line(&c, 4 + i * 5, 12 + row * 12 - up[i], 9 + i * 5, 12 + row * 12 - up[(i + 1) % 8], 4, RGB(255, 255, 255));
    return &c;
}

/* what plays, as a song that is as long as the timer, for the notification and the lock screen */
static void tell_song(void)
{
    static char told[160];
    char title[80] = "", about[160];
    size_t n = 0;
    for (int i = 0; i < SOUNDS; i++)
        if (state.on[i]) n += (size_t)snprintf(title + n, sizeof title - n, "%s%s", n ? ", " : "", name[i]);
    if (!n) strcpy(title, "Silence");
    snprintf(about, sizeof about, "%s %s", title, timers[state.timer].said);
    if (!strcmp(about, told)) return;
    strcpy(told, about);
    capk_media_song(app, &(capk_song){ .title = title, .artist = timers[state.timer].said,
                                       .length = whole() / 1000000, .icon = status_icon() });
}

static void on_media(capk_app *a, int what, int64_t arg);
static void on_tick(void *data);

/* tell the system's player how far the timer is */
static int tell_media(int on) { return capk_media(app, on, (whole() - rest()) / 1000000, on_media); }

static void on_closing(void *data) { (void)data; capk_audio_stop(app); streaming = 0; }

static void play(void)
{
    if (playing) return;
    if (!any_on()) { capk_toast(app, "Turn a sound on first"); return; }
    capk_timer_stop(&closing);
    tell_levels();
    if (!streaming) {
        capk_audio_relaxed(1);
        if (capk_audio_start(app, 2, fill, NULL) <= 0) { capk_toast(app, "The phone gives no sound output now"); return; }
        streaming = 1;
    }
    if (left && time(NULL) - held_at > PATIENCE) left = 0;
    tell_song();
    if (tell_media(1)) {
        capk_toast(app, "The phone lets nothing play now");
        capk_timer_start(&closing, 0, on_closing, NULL);
        return;
    }
    ends = whole() ? capk_now_ns() + rest() : 0;
    playing = 1;
    PUT(&ctl.ends, ends);
    PUT(&ctl.on, 1);
    LOGI("noise: playing, %s, %d s left", timers[state.timer].said, rest_secs());
    on_tick(NULL);
}

static void hold(void)
{
    if (!playing) return;
    left = ends ? rest() : 0;
    playing = 0;
    held_at = time(NULL);
    PUT(&ctl.on, 0);
    tell_media(0);
    capk_timer_stop(&tick);
    capk_timer_start(&closing, 700, on_closing, NULL);     /* the fade, and what is on its way to the speaker */
    LOGI("noise: held, %d s left", rest_secs());
    save_state();
    capk_redraw(app);
}

/* each second while it can be seen; else only when the timer ends, so that the processor can sleep */
static void on_tick(void *data)
{
    (void)data;
    if (!playing) return;
    if (ends && capk_now_ns() >= ends) {
        LOGI("noise: the end of the timer");
        hold();
        return;
    }
    int64_t ms = ends ? (ends - capk_now_ns()) / 1000000 + 1 : 0;
    if (app->resumed && (!ms || ms > 1000)) ms = 1000;
    if (ms) capk_timer_start(&tick, (int)ms, on_tick, NULL);
    capk_redraw(app);
}

/* the timer has n ns left; 0: all of it, as after its button */
static void set_rest(int64_t n)
{
    left = n;
    if (playing) {
        ends = whole() ? capk_now_ns() + (n ? n : whole()) : 0;
        PUT(&ctl.ends, ends);
        tell_media(1);
        on_tick(NULL);
    } else tell_media(0);
    LOGI("noise: the timer, %s, %d s left", timers[state.timer].said, rest_secs());
    capk_redraw(app);
}

static void set_timer(int i)
{
    state.timer = i;
    tell_song();
    set_rest(0);
    save_state();
}

/* the system's player, a headset, a call */
static void on_media(capk_app *a, int what, int64_t arg)
{
    (void)a;
    if (what == CAPK_PLAY) play();
    else if (what == CAPK_PAUSE) hold();
    else if (what == CAPK_PREVIOUS) set_rest(0);                        /* the timer from its start again */
    else if (what == CAPK_NEXT) set_timer((state.timer + 1) % TIMERS);  /* a longer one */
    else if (what == CAPK_QUIET) PUT(&ctl.quiet, (int32_t)arg);
    else if (what == CAPK_SEEK && whole()) {
        int64_t n = whole() - arg * 1000000;
        set_rest(n < SEC ? SEC : n > whole() ? whole() : n);
    }
}

/* ------------------------------------------------------------------ layout */

typedef struct {
    capk_box status, theme, rows[SOUNDS], key[SOUNDS], track[SOUNDS];
    capk_box label, timers, play;
} layout;

static int scale(const capk_app *a) { return capk_dp(a, 2); }

static layout lay(const capk_app *a)
{
    layout L = { 0 };
    int g = capk_dp(a, 8), s = scale(a), bh = capk_dp(a, 44), wide = a->width > a->height;
    capk_box in = capk_inset(capk_safe(a), g);
    int bottom = in.y + in.h;
    L.theme = (capk_box){ in.x + in.w - CAPK_THEME_W * s - g, in.y, CAPK_THEME_W * s + g, bh };
    L.status = (capk_box){ in.x, in.y, L.theme.x - g - in.x, bh };

    /* from the bottom up: PLAY, and over it the timer, or beside it where there is little height */
    int ph = capk_dp(a, 60), lh = capk_dp(a, 20);
    if (wide) {
        L.play = (capk_box){ in.x + in.w * 2 / 3, bottom - ph, in.w - in.w * 2 / 3, ph };
        L.timers = (capk_box){ in.x, bottom - bh + capk_dp(a, 4), L.play.x - g - in.x, bh - capk_dp(a, 4) };
    } else {
        L.play = (capk_box){ in.x, bottom - ph, in.w, ph };
        L.timers = (capk_box){ in.x, L.play.y - g - bh, in.w, bh };
    }
    L.label = (capk_box){ in.x, L.timers.y - lh, L.timers.w, lh };

    /* the sounds fill what is left */
    int cols = wide ? 2 : 1, n = SOUNDS / cols, top = in.y + bh + g;
    int h = ((wide ? L.play.y : L.label.y) - g - top - (n - 1) * g) / n, most = capk_dp(a, 72);
    if (h > most) h = most;
    for (int i = 0; i < SOUNDS; i++) {
        capk_box line = { in.x, top + i % n * (h + g), in.w, h }, b = capk_cell(line, i / n, cols, g);
        int kw = capk_dp(a, 96), knob = capk_dp(a, 12);
        L.rows[i] = b;
        L.key[i] = (capk_box){ b.x, b.y, kw, b.h };
        L.track[i] = (capk_box){ b.x + kw + g + knob, b.y + (b.h - capk_dp(a, 4)) / 2, b.w - kw - 2 * (g + knob), capk_dp(a, 4) };
    }
    return L;
}

/* ------------------------------------------------------------------ drawing */

/* lit: ink on a color; go: PLAY and the timer chosen, which in the dark must not light up the room */
typedef struct { uint32_t bg, face, ink, dim, key, rest, lit, go, go_ink, color[SOUNDS]; } palette;
static const palette light = {
    .bg = RGB(236, 238, 241), .face = RGB(250, 250, 247), .ink = RGB(32, 38, 46), .dim = RGB(104, 112, 124),
    .key = RGB(212, 217, 224), .rest = RGB(212, 217, 224), .lit = RGB(255, 255, 255),
    .go = RGB(52, 62, 78), .go_ink = RGB(255, 255, 255),
    .color = { RGB(104, 114, 128), RGB(206, 70, 128), RGB(142, 88, 50), RGB(38, 110, 196),
               RGB(0, 122, 140), RGB(20, 128, 92), RGB(92, 92, 188), RGB(172, 96, 8) },
};
static const palette dark = {
    .bg = RGB(16, 19, 24), .face = RGB(25, 30, 36), .ink = RGB(232, 236, 241), .dim = RGB(142, 151, 165),
    .key = RGB(42, 49, 60), .rest = RGB(52, 60, 72), .lit = RGB(16, 19, 24),
    .go = RGB(78, 92, 116), .go_ink = RGB(240, 243, 247),
    .color = { RGB(226, 230, 236), RGB(244, 144, 184), RGB(204, 146, 100), RGB(112, 172, 246),
               RGB(78, 200, 212), RGB(104, 208, 160), RGB(168, 168, 246), RGB(240, 180, 92) },
};

/* "1 h 05 min", "43 min", "50 s" */
static void say_rest(char *d, size_t n)
{
    int s = rest_secs(), m = (s + 59) / 60;
    if (s < 60) snprintf(d, n, "%d s", s);
    else if (m < 60) snprintf(d, n, "%d min", m);
    else snprintf(d, n, "%d h %02d min", m / 60, m % 60);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    int s = scale(a), big = capk_dp(a, 18), small = capk_dp(a, 14);
    char text[64], more[64] = "";
    capk_clear(c, p->bg);

    if (whole()) {
        char t[32];
        say_rest(t, sizeof t);
        snprintf(more, sizeof more, playing && rest() < FADE * SEC ? "ever quieter, %s left" : playing ? "stops in %s" : "for %s", t);
    } else strcpy(more, timers[0].said);
    strcpy(text, playing ? any_on() ? "Playing" : "Silence" : "Noise");
    int y = L.status.y + (L.status.h - capk_font_line(bold, big) - capk_font_line(sans, small)) / 2;
    capk_font_cut(c, bold, L.status.x, y, L.status.w, big, p->ink, text);
    capk_font_cut(c, sans, L.status.x, y + capk_font_line(bold, big), L.status.w, small, p->dim, more);
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);

    for (int i = 0; i < SOUNDS; i++) {
        capk_rect(c, L.rows[i].x, L.rows[i].y, L.rows[i].w, L.rows[i].h, p->face);
        capk_button_fit(c, a, L.key[i], s, state.on[i] ? p->color[i] : p->key, state.on[i] ? p->lit : p->ink, NAME[i]);
        capk_access_is(state.on[i] ? CAPK_ON : CAPK_OFF, NULL);
        seek_bar(c, a, L.track[i], state.level[i], sliding == i, p->rest, state.on[i] ? p->color[i] : p->dim);
        char loud[40];
        snprintf(loud, sizeof loud, "How loud: %s", NAME[i]);
        capk_access_slider(c, (capk_box){ L.track[i].x, L.rows[i].y, L.track[i].w, L.rows[i].h }, loud, state.level[i], NULL);
    }

    capk_font_cut(c, sans, L.label.x, L.label.y, L.label.w, small, p->dim, "Sleep timer");
    for (int i = 0; i < TIMERS; i++) {
        capk_button_fit(c, a, capk_cell(L.timers, i, TIMERS, capk_dp(a, 4)), s, i == state.timer ? p->go : p->key,
                        i == state.timer ? p->go_ink : p->ink, timers[i].label);
        capk_access_is(i == state.timer ? CAPK_CHOSEN : 0, timers[i].minutes ? timers[i].said : "No sleep timer");
    }
    capk_button(c, L.play, s * 3 / 2, p->go, p->go_ink, playing ? "PAUSE" : "PLAY");
}

/* ------------------------------------------------------------------ input */

static void changed(void)                       /* the mix, for good */
{
    if (playing) tell_song();
    save_state();
    char s[112] = "";
    size_t n = 0;
    for (int i = 0; i < SOUNDS; i++)
        if (state.on[i]) n += (size_t)snprintf(s + n, sizeof s - n, "%s %s %.0f", n ? "," : "", name[i], (double)state.level[i] * 100);
    LOGI("noise: the mix:%s", n ? s : " nothing");
}

static void slide(const layout *L, float x)
{
    state.level[sliding] = seek_at(L->track[sliding], x);
    state.on[sliding] = state.level[sliding] > 0;
    tell_levels();
}

static void press(capk_app *a, const layout *L, float x, float y)
{
    if (capk_inside(L->theme, x, y)) { capk_set_theme(a, a->theme + 1); return; }
    if (capk_inside(L->play, x, y)) { if (playing) hold(); else play(); return; }
    for (int i = 0; i < TIMERS; i++)
        if (capk_inside(capk_cell(L->timers, i, TIMERS, capk_dp(a, 4)), x, y)) { set_timer(i); return; }
    for (int i = 0; i < SOUNDS; i++) {
        if (capk_inside(L->key[i], x, y)) {
            state.on[i] = !state.on[i];
            if (state.on[i] && state.level[i] < 0.05f) state.level[i] = 0.5f;       /* it was slid down to nothing */
            tell_levels();
            changed();
            return;
        }
        if (capk_inside(L->rows[i], x, y)) { sliding = i; slide(L, x); return; }
    }
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        int k = AKeyEvent_getKeyCode(e);
        if (k != AKEYCODE_SPACE && k != AKEYCODE_MEDIA_PLAY_PAUSE) return 0;
        if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN) { if (playing) hold(); else play(); }
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    switch (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN: press(a, &L, x, y); break;
    case AMOTION_EVENT_ACTION_MOVE: if (sliding >= 0) slide(&L, x); break;
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_CANCEL:
        if (sliding >= 0) changed();
        sliding = -1;
        break;
    default: return 1;
    }
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ starting */

static void on_life(int resumed)
{
    (void)resumed;
    if (sliding >= 0) { sliding = -1; changed(); }
    on_tick(NULL);                              /* each second, or not */
}

void app_init(capk_app *a)
{
    static int once;
    app = a;
    if (!once) {                                /* once per process; activities come and go */
        once = 1;
        sans = capk_font_system("sans-serif");
        bold = capk_font_system_style("sans-serif", 1, 0);
        if (!bold) bold = sans;
        sounds_seed(&made, (uint64_t)time(NULL) << 32 ^ (uint64_t)capk_now_ns());
        struct saved was;
        if (capk_load_into(a, "noise.state", &was, sizeof was) && was.version == STATE) state = was;
        if (state.timer < 0 || state.timer >= TIMERS) state.timer = 0;
        for (int i = 0; i < SOUNDS; i++) if (!(state.level[i] >= 0 && state.level[i] <= 1)) state.level[i] = 0.5f;
    }
    capk_on_lifecycle(on_life);
}
