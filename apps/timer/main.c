/* timer: a stopwatch with laps, and a countdown timer that rings.
 *
 * Every time is a CLOCK_BOOTTIME instant, which keeps counting while the phone sleeps
 * (CLOCK_MONOTONIC stops). The state is saved to a file after each change, so a running
 * stopwatch or timer carries on when the app is closed, or killed in the background, and
 * started again. A reboot restarts the clock: then both are stopped where they were saved.
 *
 * The countdown's end is a timerfd on the main thread's ALooper, armed at the end instant:
 * it fires whether or not anything is drawing. While the timer rings, a second timerfd ticks
 * once a second to vibrate; the beeps come from an AAudio stream that is open only then.
 *
 * Away from the screen, notifications take over: a running stopwatch or timer shows as one,
 * with a clock the system keeps going (a status bar chip on Android 16+). Android freezes an
 * app in the background, so an alarm (capk_wake_at) thaws it when the countdown ends; the
 * timerfd then fires, and an alert notification rings and opens the app on the lock screen.
 * If Android killed the app meanwhile, it rings when the user next opens it. */
#include "capk.h"
#include <android/looper.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define SEC 1000000000LL
#define MAX_LAPS 99
#define RING_FOR (60 * SEC)            /* then it goes quiet, still showing TIME'S UP */

enum { TAB_STOPWATCH, TAB_TIMER };
enum { T_IDLE, T_RUNNING, T_PAUSED, T_DONE };

/* saved to timer.dat after every change */
static struct {
    uint32_t magic;
    int32_t tab;
    int32_t sw_running, nlaps;
    int64_t sw_start;                   /* running: when it would have started from 0 */
    int64_t sw_stopped;                 /* stopped: the time it shows */
    int64_t laps[MAX_LAPS];             /* the stopwatch's time at each lap */
    int32_t t_state, pad;
    int64_t t_set;                      /* the duration chosen */
    int64_t t_end;                      /* running or done: when it ends (ended) */
    int64_t t_left;                     /* paused: what is left */
    int64_t saved_at;                   /* to notice a reboot */
} st;
#define MAGIC 0x54494d31u               /* "TIM1" */

static capk_app *app;
static int end_fd = -1, ring_fd = -1;
static int ringing;
enum { N_TIMER = 1, N_STOPWATCH };       /* notification ids */
static void fmt(char *out, size_t size, int64_t ns, int cs);

static int64_t now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * SEC + ts.tv_nsec;
}

static void save(void)
{
    st.saved_at = now();
    if (capk_save(app, "timer.dat", &st, sizeof st)) LOGE("timer: cannot save");
}

static int64_t sw_time(int64_t t) { return st.sw_running ? t - st.sw_start : st.sw_stopped; }

/* ------------------------------------------------------------------ the ring */

static int32_t beeping;                 /* shared with the audio thread */
#define PUT(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define GET(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)

/* three short beeps a second, 880 Hz, with 5 ms ramps so they do not click */
static void fill(void *user, float *out, int frames, int channels, int rate)
{
    (void)user;
    static uint32_t n;
    static float phase;
    int on = GET(&beeping);
    for (int i = 0; i < frames; i++, n++) {
        uint32_t t = n % (uint32_t)rate, slot = t * 10 / (uint32_t)rate;
        float in_slot = (float)(t - slot * (uint32_t)rate / 10) / (float)rate;   /* seconds */
        float env = 0;
        if (on && (slot == 0 || slot == 2 || slot == 4)) {
            env = in_slot < 0.005f ? in_slot / 0.005f : 1;
            if (0.1f - in_slot < 0.005f) env = (0.1f - in_slot) / 0.005f;
            if (env < 0) env = 0;
        }
        phase += 880.0f / (float)rate;
        if (phase >= 1) phase -= 1;
        float v = 0.3f * env * sinf(6.2831853f * phase);
        for (int c = 0; c < channels; c++) out[i * channels + c] = v;
    }
}

static void arm(int fd, int64_t at, int64_t every)
{
    struct itimerspec it = { { every / SEC, every % SEC }, { at / SEC, at % SEC } };
    if (timerfd_settime(fd, at ? TFD_TIMER_ABSTIME : 0, &it, NULL))
        LOGE("timer: timerfd_settime failed");
}

static void ring(int on)
{
    if (on == ringing) return;
    ringing = on;
    PUT(&beeping, on);
    if (on) {
        LOGI("timer: ringing");
        if (capk_audio_start(app, 1, fill, NULL) < 0) LOGI("timer: no sound");
        arm(ring_fd, now(), SEC);       /* the first tick right away */
    } else {
        capk_audio_stop(app);
        arm(ring_fd, 0, 0);
    }
}

/* the countdown's end, or 0 for none: a timerfd, and an alarm to thaw the app for it */
static void set_end(int64_t at)
{
    arm(end_fd, at, 0);
    capk_wake_at(app, at);
}

static void notify_done(void);

/* the countdown is over: show it, and ring unless that was long ago */
static void expire(void)
{
    set_end(0);
    capk_lock_screen(app, 1);           /* the alert may open it on the lock screen: show there */
    if (st.t_state != T_DONE) {
        st.t_state = T_DONE;
        save();
        LOGI("timer: done");
    }
    if (app->resumed) ring(now() < st.t_end + RING_FOR);
    else notify_done();                 /* away: the system rings, and opens the app */
    capk_redraw(app);
}

static int on_end(int fd, int events, void *data)
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n && st.t_state == T_RUNNING) expire();
    return 1;
}

static int on_ring_tick(int fd, int events, void *data)
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) != (ssize_t)sizeof n || !ringing) return 1;
    if (now() >= st.t_end + RING_FOR) { ring(0); capk_redraw(app); return 1; }
    if (app->resumed) capk_vibrate(app, 400);       /* JNI: only with a live activity */
    return 1;
}

/* ------------------------------------------------------------------ away from the screen */

/* the status bar icon: a stopwatch, white on clear */
static const capk_canvas *notice_icon(void)
{
    static uint32_t px[48 * 48];
    static capk_canvas c = { px, 48, 48, 48 };
    if (!px[24 * 48 + 24]) {
        uint32_t on = RGB(255, 255, 255);
        capk_rect(&c, 21, 2, 6, 6, on);
        capk_circle(&c, 24, 27, 19, on);
        capk_circle(&c, 24, 27, 14, 0);
        capk_line(&c, 24, 27, 24, 16, 4, on);
        capk_circle(&c, 24, 27, 3, on);
    }
    return &c;
}

static void notify_done(void)
{
    char text[32];
    int64_t left = st.t_end + RING_FOR - now();
    fmt(text, sizeof text, st.t_set, 0);
    strcat(text, " timer");             /* and a clock counting the time since it ended */
    capk_notice n = { "Time's up", text, st.t_end, 0, 1, (int)(left / SEC), notice_icon() };
    if (left > SEC && capk_notify(app, N_TIMER, &n) == 0) LOGI("timer: alert posted");
}

/* the app leaves the screen: what runs goes on as notifications; back: they go */
static void on_life(int resumed)
{
    int64_t t = now();
    if (resumed) {
        capk_notify_cancel(app, N_TIMER);
        capk_notify_cancel(app, N_STOPWATCH);
        if (st.t_state == T_DONE) ring(t < st.t_end + RING_FOR);
        return;
    }
    if (st.sw_running) {
        capk_notice n = { "Stopwatch", NULL, st.sw_start, 0, 0, 0, notice_icon() };
        capk_notify(app, N_STOPWATCH, &n);
    }
    char left[32];
    if (st.t_state == T_RUNNING) {
        strcpy(left, "of ");
        fmt(left + 3, sizeof left - 3, st.t_set, 0);
        capk_notice n = { "Timer", left, st.t_end, 1, 0, 0, notice_icon() };
        capk_notify(app, N_TIMER, &n);
    } else if (st.t_state == T_PAUSED) {
        fmt(left, sizeof left, st.t_left, 0);
        strcat(left, " left");
        capk_notice n = { "Timer paused", left, 0, 0, 0, 0, notice_icon() };
        capk_notify(app, N_TIMER, &n);
    } else if (st.t_state == T_DONE && ringing) {
        /* left while ringing: the ring stops, and a quiet notice stays. Not the alert, whose
           full-screen intent would bring the app straight back */
        ring(0);
        fmt(left, sizeof left, st.t_set, 0);
        strcat(left, " timer");
        capk_notice n = { "Time's up", left, st.t_end, 0, 0, 0, notice_icon() };
        capk_notify(app, N_TIMER, &n);
    }
}

/* the first start of either: ask to show notifications (Android 13+) */
static void ask_to_notify(void)
{
    capk_permission(app, "android.permission.POST_NOTIFICATIONS", 1);
}

/* ------------------------------------------------------------------ actions */

static void sw_start_stop(void)
{
    int64_t t = now();
    if (st.sw_running) { st.sw_stopped = t - st.sw_start; st.sw_running = 0; }
    else { st.sw_start = t - st.sw_stopped; st.sw_running = 1; ask_to_notify(); }
    save();
}

static void sw_lap_reset(void)
{
    if (st.sw_running) {
        if (st.nlaps < MAX_LAPS) st.laps[st.nlaps++] = sw_time(now());
    } else {
        st.sw_stopped = 0;
        st.nlaps = 0;
    }
    save();
}

static void t_start_pause(void)
{
    int64_t t = now();
    if (st.t_state == T_RUNNING) {
        st.t_left = st.t_end - t;
        st.t_state = T_PAUSED;
        set_end(0);
    } else if (st.t_set > 0) {
        st.t_end = t + (st.t_state == T_PAUSED ? st.t_left : st.t_set);
        st.t_state = T_RUNNING;
        set_end(st.t_end);
        ask_to_notify();
    }
    save();
}

static void t_reset(void)
{
    st.t_state = T_IDLE;
    set_end(0);
    ring(0);
    capk_notify_cancel(app, N_TIMER);
    capk_lock_screen(app, 0);
    save();
}

static void t_add(int64_t d)
{
    st.t_set += d;
    if (st.t_set < 0) st.t_set = 0;
    if (st.t_set > 99 * 3600 * SEC) st.t_set = 99 * 3600 * SEC;
    save();
}

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }
static int margin(capk_app *a) { return capk_dp(a, 16); }
static int gap(capk_app *a) { return capk_dp(a, 8); }
static int button_h(capk_app *a) { return capk_dp(a, 56); }
static capk_box area(capk_app *a) { return capk_inset(capk_safe(a), margin(a)); }
/* the top row: the two tabs, then the theme button */
static capk_box theme_box(capk_app *a)
{
    capk_box r = area(a);
    int w = CAPK_THEME_W * scale(a) * 3 / 4;
    capk_box b = { r.x + r.w - w, r.y, w, capk_dp(a, 48) };
    return b;
}
static capk_box tab(capk_app *a, int i)
{
    capk_box r = area(a);
    r.w -= theme_box(a).w + gap(a);
    r.h = capk_dp(a, 48);
    return capk_cell(r, i, 2, gap(a));
}
/* the big digits: 8 cells ("00:00.00") across nearly the whole width, if the height allows */
static int digit_scale(capk_app *a)
{
    capk_box r = area(a);
    int s = r.w / (9 * 6), max = r.h / 5 / 7;
    return s < max ? s : max;
}
static capk_box digits(capk_app *a)
{
    capk_box r = area(a), t = tab(a, 0);
    capk_box b = { r.x, t.y + t.h + capk_dp(a, 24), r.w, 7 * digit_scale(a) };
    return b;
}
/* row i of buttons under the digits (and, for the timer, under the progress bar) */
static capk_box row(capk_app *a, int i)
{
    capk_box d = digits(a);
    int y = d.y + d.h + capk_dp(a, 40) + i * (button_h(a) + gap(a));
    capk_box b = { d.x, y, d.w, button_h(a) };
    return b;
}

static const char *const presets[4] = { "1 MIN", "3 MIN", "5 MIN", "10 MIN" };
static const int64_t preset_ns[4] = { 60 * SEC, 180 * SEC, 300 * SEC, 600 * SEC };
static const char *const steps[4] = { "-1 MIN", "+1 MIN", "-10 S", "+10 S" };
static const int64_t step_ns[4] = { -60 * SEC, 60 * SEC, -10 * SEC, 10 * SEC };

/* ------------------------------------------------------------------ drawing */

/* "12:34.56", or "1:02:34.56" past an hour; cs: with hundredths */
static void fmt(char *out, size_t size, int64_t ns, int cs)
{
    if (ns < 0) ns = 0;
    int64_t h = ns / (3600 * SEC), m = ns / (60 * SEC) % 60, s = ns / SEC % 60;
    int64_t c = ns / (SEC / 100) % 100;
    if (h && cs) snprintf(out, size, "%d:%02d:%02d.%02d", (int)h, (int)m, (int)s, (int)c);
    else if (h) snprintf(out, size, "%d:%02d:%02d", (int)h, (int)m, (int)s);
    else if (cs) snprintf(out, size, "%02d:%02d.%02d", (int)m, (int)s, (int)c);
    else snprintf(out, size, "%02d:%02d", (int)m, (int)s);
}

/* the colors, light and dark; INK is also the background of a dark button, with BG on it */
typedef struct { uint32_t bg, ink, accent, btn, dim; } palette;
static const palette light = {
    RGB(246, 244, 238), RGB(30, 32, 40), RGB(200, 80, 40), RGB(220, 216, 206), RGB(110, 110, 120),
};
static const palette dark = {
    RGB(24, 24, 28), RGB(236, 234, 228), RGB(220, 96, 56), RGB(54, 54, 60), RGB(130, 130, 140),
};
static const palette *pal = &light;
#define BG     (pal->bg)
#define INK    (pal->ink)
#define ACCENT (pal->accent)
#define BTN    (pal->btn)
#define DIM    (pal->dim)

static void big(capk_canvas *c, capk_app *a, const char *text, uint32_t color)
{
    capk_box d = digits(a);
    int s = capk_text_fit(digit_scale(a), 1, d.w, text);
    capk_text(c, d.x + (d.w - capk_text_width(s, text)) / 2, d.y + (d.h - 7 * s) / 2, s, color,
              text);
}

static void draw_stopwatch(capk_app *a, capk_canvas *c, int64_t t)
{
    int s = scale(a), lh = CAPK_LINE * s;
    char line[64];
    fmt(line, sizeof line, sw_time(t), 1);
    big(c, a, line, INK);
    capk_box r = row(a, 0);
    capk_button(c, capk_cell(r, 0, 2, gap(a)), s, st.sw_running ? INK : ACCENT,
                st.sw_running ? BG : RGB(255, 255, 255), st.sw_running ? "STOP" : "START");
    capk_button(c, capk_cell(r, 1, 2, gap(a)), s, BTN, INK, st.sw_running ? "LAP" : "RESET");

    /* the laps, newest first: number, the lap's own time, the total */
    int y = r.y + r.h + capk_dp(a, 24), bottom = a->height - a->safe_bottom - margin(a);
    for (int i = st.nlaps - 1; i >= 0 && y + 7 * s <= bottom; i--, y += lh) {
        char split[24], total[24];
        fmt(split, sizeof split, st.laps[i] - (i ? st.laps[i - 1] : 0), 1);
        fmt(total, sizeof total, st.laps[i], 1);
        snprintf(line, sizeof line, "LAP %-2d  %s  %s", i + 1, split, total);
        capk_text(c, r.x, y, s, i == st.nlaps - 1 ? INK : DIM, line);
    }
}

static void draw_timer(capk_app *a, capk_canvas *c, int64_t t)
{
    int s = scale(a);
    char line[64];
    if (st.t_state == T_DONE) {
        /* TIME'S UP, and how long ago, flashing while it rings */
        int flash = ringing && (t - st.t_end) / (SEC / 2) % 2 == 0;
        if (flash) {
            capk_box d = digits(a);
            capk_rect(c, 0, d.y - capk_dp(a, 16), c->w, d.h + capk_dp(a, 32), ACCENT);
        }
        snprintf(line, sizeof line, "-");
        fmt(line + 1, sizeof line - 1, t - st.t_end, 0);
        big(c, a, line, flash ? RGB(255, 255, 255) : ACCENT);
        capk_box r = row(a, 0);
        capk_text_center(c, r, s, ACCENT, "TIME'S UP");
        capk_button(c, row(a, 1), s, ACCENT, RGB(255, 255, 255), "STOP");
        return;
    }

    int64_t left = st.t_state == T_RUNNING ? st.t_end - t
                 : st.t_state == T_PAUSED ? st.t_left : st.t_set;
    /* show whole seconds rounded up: the timer ends as it shows 00:00 */
    fmt(line, sizeof line, left > 0 ? (left + SEC - 1) / SEC * SEC : 0, 0);
    big(c, a, line, st.t_state == T_PAUSED ? DIM : INK);

    if (st.t_state != T_IDLE && st.t_set > 0) {        /* how much is left */
        capk_box d = digits(a);
        int h = capk_dp(a, 6), y = d.y + d.h + capk_dp(a, 16);
        int w = (int)((double)d.w * (double)(left < 0 ? 0 : left) / (double)st.t_set);
        capk_rect(c, d.x, y, d.w, h, BTN);
        capk_rect(c, d.x, y, w, h, ACCENT);
    }

    int r0 = 0;
    if (st.t_state == T_IDLE) {
        for (int i = 0; i < 4; i++) {
            capk_button(c, capk_cell(row(a, 0), i, 4, gap(a)), s, BTN, INK, presets[i]);
            capk_button(c, capk_cell(row(a, 1), i, 4, gap(a)), s, BTN, INK, steps[i]);
        }
        r0 = 2;
    }
    capk_box r = row(a, r0);
    const char *go = st.t_state == T_RUNNING ? "PAUSE"
                   : st.t_state == T_PAUSED ? "RESUME" : "START";
    capk_button(c, capk_cell(r, 0, 2, gap(a)), s, st.t_state == T_RUNNING ? INK : ACCENT,
                st.t_state == T_RUNNING ? BG : RGB(255, 255, 255), go);
    capk_button(c, capk_cell(r, 1, 2, gap(a)), s, BTN, INK, "RESET");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    int64_t t = now();
    int s = scale(a);
    pal = a->dark ? &dark : &light;
    capk_clear(c, BG);
    for (int i = 0; i < 2; i++) {
        int on = st.tab == i;
        capk_button(c, tab(a, i), s, on ? INK : BTN, on ? BG : INK,
                    i == TAB_STOPWATCH ? "STOPWATCH" : "TIMER");
    }
    capk_theme_button(c, a, theme_box(a), s, BTN, INK);
    if (st.tab == TAB_STOPWATCH) draw_stopwatch(a, c, t);
    else draw_timer(a, c, t);
    /* redraw every frame only while something on screen moves */
    capk_animate(a, st.tab == TAB_STOPWATCH ? st.sw_running
                                             : st.t_state == T_RUNNING || st.t_state == T_DONE);
}

/* ------------------------------------------------------------------ input */

static int hit(capk_box b, float x, float y) { return capk_inside(b, x, y); }

static void tap(capk_app *a, float x, float y)
{
    if (hit(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return; }
    for (int i = 0; i < 2; i++)
        if (hit(tab(a, i), x, y)) { st.tab = i; save(); return; }
    if (st.tab == TAB_STOPWATCH) {
        capk_box r = row(a, 0);
        if (hit(capk_cell(r, 0, 2, gap(a)), x, y)) sw_start_stop();
        else if (hit(capk_cell(r, 1, 2, gap(a)), x, y)) sw_lap_reset();
        return;
    }
    if (st.t_state == T_DONE) {
        if (hit(row(a, 1), x, y)) t_reset();
        return;
    }
    int r0 = 0;
    if (st.t_state == T_IDLE) {
        for (int i = 0; i < 4; i++) {
            if (hit(capk_cell(row(a, 0), i, 4, gap(a)), x, y)) {
                st.t_set = 0;
                t_add(preset_ns[i]);
            }
            if (hit(capk_cell(row(a, 1), i, 4, gap(a)), x, y)) t_add(step_ns[i]);
        }
        r0 = 2;
    }
    capk_box r = row(a, r0);
    if (hit(capk_cell(r, 0, 2, gap(a)), x, y)) t_start_pause();
    else if (hit(capk_cell(r, 1, 2, gap(a)), x, y)) t_reset();
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        /* a hardware keyboard: space starts and stops, L laps, R resets, tab switches */
        if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 0;
        switch (AKeyEvent_getKeyCode(e)) {
        case AKEYCODE_SPACE:
            if (st.tab == TAB_STOPWATCH) sw_start_stop();
            else if (st.t_state == T_DONE) t_reset();
            else t_start_pause();
            break;
        case AKEYCODE_L: if (st.tab == TAB_STOPWATCH && st.sw_running) sw_lap_reset(); break;
        case AKEYCODE_R:
            if (st.tab == TAB_TIMER) t_reset();
            else if (!st.sw_running) sw_lap_reset();
            break;
        case AKEYCODE_TAB: st.tab = !st.tab; save(); break;
        default: return 0;
        }
        capk_redraw(a);
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION
        || (AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 0;
    tap(a, AMotionEvent_getX(e, 0), AMotionEvent_getY(e, 0));
    capk_redraw(a);
    return 1;
}

/* ------------------------------------------------------------------ start */

static int timer_fd(ALooper_callbackFunc cb)
{
    int fd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd < 0) { LOGE("timer: timerfd_create failed"); return -1; }
    ALooper_addFd(ALooper_forThread(), fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, cb, NULL);
    return fd;
}

void app_init(capk_app *a)
{
    app = a;
    capk_on_lifecycle(on_life);
    if (end_fd < 0) {                   /* once per process: app_init runs at each onCreate */
        end_fd = timer_fd(on_end);
        ring_fd = timer_fd(on_ring_tick);
    }
    int64_t t = now();
    if (capk_load_into(a, "timer.dat", &st, sizeof st) && st.magic == MAGIC) {
        if (st.saved_at > t) {          /* rebooted: CLOCK_BOOTTIME started again */
            LOGI("timer: the device restarted; stopping both where they were");
            if (st.sw_running) { st.sw_stopped = st.saved_at - st.sw_start; st.sw_running = 0; }
            if (st.t_state == T_RUNNING) {
                st.t_left = st.t_end - st.saved_at;
                st.t_state = T_PAUSED;
            }
            if (st.t_state == T_DONE) st.t_state = T_IDLE;
            save();
        }
        LOGI("timer: restored: stopwatch %s, timer state %d",
             st.sw_running ? "running" : "stopped", (int)st.t_state);
    } else {
        memset(&st, 0, sizeof st);
        st.magic = MAGIC;
        st.t_set = 5 * 60 * SEC;
    }
    if (st.t_state == T_RUNNING) {
        if (t >= st.t_end) expire();    /* it ended while the app was not running */
        else set_end(st.t_end);
    } else if (st.t_state == T_DONE) {
        capk_lock_screen(a, 1);         /* before the window: opened by the alert, show there */
        ring(t < st.t_end + RING_FOR);
    }
}
