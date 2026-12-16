/* timer: a stopwatch with laps, a countdown timer of up to 99 hours, and an alarm for a time
 * of day on a chosen day; the timer and the alarm ring.
 *
 * Every time is a CLOCK_BOOTTIME instant, which keeps counting while the phone sleeps
 * (CLOCK_MONOTONIC stops). The alarm is kept as the wall-clock time it is for, and its
 * CLOCK_BOOTTIME instant worked out again whenever the app starts or comes back. The state is
 * saved to a file after each change, so a running stopwatch, timer or alarm carries on when
 * the app is closed, or killed in the background, and started again. A reboot restarts the
 * clock: then the stopwatch and the timer are stopped where they were saved, and the alarm,
 * being for a time of day, still goes off at it: Android starts the app after a reboot,
 * without its activity, and app_init sets the alarm again.
 *
 * Each countdown's end is a timerfd on the main thread's ALooper, armed at the end instant: it
 * fires whether or not anything is drawing. While one rings, another timerfd ticks once a
 * second to vibrate; the beeps come from an AAudio stream that is open only then.
 *
 * Away from the screen, notifications take over: a running stopwatch, timer or alarm shows as
 * one, with a clock the system keeps going (a status bar chip on Android 16+). Android freezes
 * an app in the background, so an alarm (capk_wake_at, for the first end to come) thaws it
 * when a countdown ends; the timerfd then fires, and an alert notification rings and opens the
 * app on the lock screen. If the app was killed meanwhile, or swiped off the recents, the
 * alarm starts it again without its activity, and app_init posts the alert. */
#include "capk.h"
#include <android/looper.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define SEC 1000000000LL
#define DAY (24 * 3600)                /* seconds */
#define MAX_LAPS 99
#define RING_FOR (60 * SEC)            /* then it goes quiet, still showing TIME'S UP */
#define SNOOZE 600                     /* seconds */

enum { TAB_STOPWATCH, TAB_TIMER, TAB_ALARM, NTABS };
static const char *const tab_name[NTABS] = { "STOPWATCH", "TIMER", "ALARM" };
enum { CD_TIMER, CD_ALARM, NCD };       /* the two countdowns */
enum { T_IDLE, T_RUNNING, T_PAUSED, T_DONE };

typedef struct {
    int32_t state, pad;
    int64_t set;                        /* the timer: the duration chosen */
    int64_t end;                        /* running or done: when it ends (ended) */
    int64_t left;                       /* the timer, paused: what is left */
    int64_t at;                         /* the alarm: the time it is for, seconds since 1970 */
} countdown;

/* saved to timer.dat after every change */
static struct {
    uint32_t magic;
    int32_t tab;
    int32_t sw_running, nlaps;
    int64_t sw_start;                   /* running: when it would have started from 0 */
    int64_t sw_stopped;                 /* stopped: the time it shows */
    int64_t laps[MAX_LAPS];             /* the stopwatch's time at each lap */
    countdown cd[NCD];
    int64_t saved_at;                   /* to notice a reboot */
} st;
#define MAGIC 0x54494d32u               /* "TIM2" */
#define TM (st.cd[CD_TIMER])
#define AL (st.cd[CD_ALARM])

static capk_app *app;
static int end_fd[NCD] = { -1, -1 }, ring_fd = -1, tick_fd = -1;
static int ringing, ticking;
enum { N_TIMER = 1, N_STOPWATCH, N_ALARM };     /* notification ids */
static const int note_id[NCD] = { N_TIMER, N_ALARM };
static void fmt(char *out, size_t size, int64_t ns, int cs);
static void alarm_next(void);

static int64_t now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return ts.tv_sec * SEC + ts.tv_nsec;
}

static int64_t wall(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec * SEC + ts.tv_nsec;
}

/* the alarm's wall-clock time as a CLOCK_BOOTTIME instant */
static int64_t alarm_end(void) { return now() + (AL.at * SEC - wall()); }

static void save(void)
{
    st.saved_at = now();
    if (capk_save(app, "timer.dat", &st, sizeof st)) LOGE("timer: cannot save");
}

static int64_t sw_time(int64_t t) { return st.sw_running ? t - st.sw_start : st.sw_stopped; }

/* "07:30", the alarm's time of day */
static void clock_text(char *out, size_t size, int64_t at)
{
    time_t a = (time_t)at;
    struct tm tm;
    localtime_r(&a, &tm);
    snprintf(out, size, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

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

/* countdown i has ended and still rings at t */
static int due(int i, int64_t t) { return st.cd[i].state == T_DONE && t < st.cd[i].end + RING_FOR; }
static int any_due(int64_t t) { return due(CD_TIMER, t) || due(CD_ALARM, t); }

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

/* each running countdown's timerfd at its end, and an alarm to thaw the app for the first */
static void arm_ends(void)
{
    int64_t first = 0;
    for (int i = 0; i < NCD; i++) {
        int on = st.cd[i].state == T_RUNNING;
        arm(end_fd[i], on ? st.cd[i].end : 0, 0);
        if (on && (!first || st.cd[i].end < first)) first = st.cd[i].end;
    }
    capk_wake_at(app, first);
}

static void notify_done(int i);

/* a redraw once a second, on (1) or off */
static void tick(int on)
{
    if (on == ticking) return;
    ticking = on;
    arm(tick_fd, on ? now() + SEC : 0, on ? SEC : 0);
}

static int on_tick(int fd, int events, void *data)
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n) capk_redraw(app);
    return 1;
}

/* countdown i is over: show it, and ring unless that was long ago */
static void expire(int i)
{
    capk_lock_screen(app, 1);           /* the alert may open it on the lock screen: show there */
    if (st.cd[i].state != T_DONE) {
        st.cd[i].state = T_DONE;
        save();
        LOGI(i == CD_TIMER ? "timer: done" : "timer: alarm done");
    }
    arm_ends();
    if (app->resumed) ring(any_due(now()));
    else notify_done(i);                /* away: the system rings, and opens the app */
    capk_redraw(app);
}

static int on_end(int fd, int events, void *data)
{
    (void)events;
    int i = (int)(intptr_t)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n && st.cd[i].state == T_RUNNING) expire(i);
    return 1;
}

static int on_ring_tick(int fd, int events, void *data)
{
    (void)events; (void)data;
    uint64_t n;
    if (read(fd, &n, sizeof n) != (ssize_t)sizeof n || !ringing) return 1;
    if (!any_due(now())) { ring(0); capk_redraw(app); return 1; }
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

/* what ended: "5:00 timer", or "07:30 alarm" */
static void what(int i, char *out, size_t size)
{
    if (i == CD_TIMER) fmt(out, size, TM.set, 0);
    else clock_text(out, size, AL.at);
    size_t n = strlen(out);
    snprintf(out + n, size - n, i == CD_TIMER ? " timer" : " alarm");
}

static void notify_done(int i)
{
    char text[32];
    int64_t left = st.cd[i].end + RING_FOR - now();
    what(i, text, sizeof text);         /* and a clock counting the time since it ended */
    capk_notice n = { i == CD_TIMER ? "Time's up" : "Alarm", text, st.cd[i].end, 0, 1,
                      (int)(left / SEC), notice_icon() };
    if (left > SEC && capk_notify(app, note_id[i], &n) == 0) LOGI("timer: alert posted");
}

/* the app comes back: the alarm's instant again from its time of day (the clock or the time
   zone may have changed), its timerfd rearmed */
static void alarm_sync(void)
{
    if (AL.state == T_RUNNING || AL.state == T_DONE) AL.end = alarm_end();
    if (AL.state == T_IDLE) alarm_next();
    arm_ends();
}

/* the app leaves the screen: what runs goes on as notifications; back: they go */
static void on_life(int resumed)
{
    int64_t t = now();
    if (resumed) {
        capk_notify_cancel(app, N_TIMER);
        capk_notify_cancel(app, N_STOPWATCH);
        capk_notify_cancel(app, N_ALARM);
        alarm_sync();
        if (AL.state == T_RUNNING && t >= AL.end) expire(CD_ALARM);
        ring(any_due(t));
        return;
    }
    tick(0);                            /* app_draw turns it on again */
    if (st.sw_running) {
        capk_notice n = { "Stopwatch", NULL, st.sw_start, 0, 0, 0, notice_icon() };
        capk_notify(app, N_STOPWATCH, &n);
    }
    char text[48];
    if (TM.state == T_RUNNING) {
        strcpy(text, "of ");
        fmt(text + 3, sizeof text - 3, TM.set, 0);
        capk_notice n = { "Timer", text, TM.end, 1, 0, 0, notice_icon() };
        capk_notify(app, N_TIMER, &n);
    } else if (TM.state == T_PAUSED) {
        fmt(text, sizeof text, TM.left, 0);
        strcat(text, " left");
        capk_notice n = { "Timer paused", text, 0, 0, 0, 0, notice_icon() };
        capk_notify(app, N_TIMER, &n);
    }
    if (AL.state == T_RUNNING) {
        strcpy(text, "at ");
        clock_text(text + 3, sizeof text - 3, AL.at);
        capk_notice n = { "Alarm", text, AL.end, 1, 0, 0, notice_icon() };
        capk_notify(app, N_ALARM, &n);
    }
    /* left while ringing: the ring stops, and a quiet notice stays. Not the alert, whose
       full-screen intent would bring the app straight back */
    for (int i = 0; i < NCD; i++)
        if (ringing && due(i, t)) {
            what(i, text, sizeof text);
            capk_notice n = { i == CD_TIMER ? "Time's up" : "Alarm", text, st.cd[i].end, 0, 0,
                              0, notice_icon() };
            capk_notify(app, note_id[i], &n);
        }
    ring(0);
}

/* the first start of any: ask to show notifications (Android 13+) */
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
    if (TM.state == T_RUNNING) {
        TM.left = TM.end - t;
        TM.state = T_PAUSED;
    } else if (TM.set > 0) {
        TM.end = t + (TM.state == T_PAUSED ? TM.left : TM.set);
        TM.state = T_RUNNING;
        char text[32];
        fmt(text, sizeof text, TM.end - t, 0);
        LOGI("timer: started, %s", text);
        ask_to_notify();
    }
    arm_ends();
    save();
}

/* countdown i back to waiting (the alarm: for the same time on the next day it comes) */
static void cd_reset(int i)
{
    st.cd[i].state = T_IDLE;
    if (i == CD_ALARM) alarm_next();
    arm_ends();
    ring(app->resumed && any_due(now()));
    capk_notify_cancel(app, note_id[i]);
    if (TM.state != T_DONE && AL.state != T_DONE) capk_lock_screen(app, 0);
    save();
}

static void t_add(int64_t d)
{
    TM.set += d;
    if (TM.set < 0) TM.set = 0;
    if (TM.set > 99 * 3600 * SEC) TM.set = 99 * 3600 * SEC;
    save();
}

/* the alarm's time moved by days, hours and minutes, on the clock (mktime minds summer time),
   to its next time to come: a time already past goes to the next day. Up to a year ahead. */
static void alarm_move(int days, int hours, int minutes)
{
    time_t at = (time_t)AL.at, t = time(NULL);
    if (at < t - 366 * DAY) at = (t / 60 + 1) * 60;      /* none, or long gone: from now */
    struct tm tm;
    localtime_r(&at, &tm);
    tm.tm_mday += days;
    tm.tm_hour += hours;
    tm.tm_min += minutes;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;
    time_t n = mktime(&tm);
    for (int k = 0; n != (time_t)-1 && n <= t && k < 400; k++) {
        tm.tm_mday++;
        tm.tm_isdst = -1;
        n = mktime(&tm);
    }
    if (n == (time_t)-1 || n <= t || n > t + 366 * DAY) return;
    AL.at = n;
}

static void alarm_next(void) { alarm_move(0, 0, 0); }

/* the next whole minute: from there, the steps set it */
static void alarm_from_now(void)
{
    AL.at = (time(NULL) / 60 + 1) * 60;
    save();
}

static void day_text(char *out, size_t size, int64_t at);

static void alarm_set(void)
{
    alarm_next();                       /* a time passed while it was shown */
    AL.end = alarm_end();
    AL.state = T_RUNNING;
    arm_ends();
    ask_to_notify();
    save();
    char day[24], hm[8];
    day_text(day, sizeof day, AL.at);
    clock_text(hm, sizeof hm, AL.at);
    LOGI("timer: alarm set for %s %s, in %lld s", day, hm, (long long)((AL.end - now()) / SEC));
}

static void alarm_snooze(void)
{
    AL.at = time(NULL) + SNOOZE;
    AL.end = alarm_end();
    AL.state = T_RUNNING;
    arm_ends();
    ring(app->resumed && any_due(now()));
    capk_notify_cancel(app, N_ALARM);
    if (TM.state != T_DONE) capk_lock_screen(app, 0);
    save();
    char hm[8];
    clock_text(hm, sizeof hm, AL.at);
    LOGI("timer: alarm snoozed to %s", hm);
}

/* ------------------------------------------------------------------ layout */

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }
static int margin(capk_app *a) { return capk_dp(a, 16); }
static int gap(capk_app *a) { return capk_dp(a, 8); }
static int button_h(capk_app *a) { return capk_dp(a, 56); }
static capk_box area(capk_app *a) { return capk_inset(capk_safe(a), margin(a)); }
/* landscape: the digits on the left, the buttons on the right */
static int wide(capk_app *a) { capk_box r = area(a); return r.w > r.h; }
/* the top row: the tabs, then the theme button */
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
    return capk_cell(r, i, NTABS, gap(a));
}
static int below_tabs(capk_app *a) { capk_box t = tab(a, 0); return t.y + t.h + capk_dp(a, 24); }
/* the big digits: 8 cells ("00:00.00") across nearly the whole width (half, in landscape), if
   the height allows; in portrait there must be room for 4 rows of buttons under them */
static int digit_scale(capk_app *a)
{
    capk_box r = area(a);
    int w = wide(a) ? (r.w - gap(a)) / 2 : r.w, s = w / (9 * 6), max = r.h / 5 / 7;
    if (!wide(a)) {
        int room = r.y + r.h - below_tabs(a) - capk_dp(a, 40) - 4 * (button_h(a) + gap(a));
        if (room / 7 < max) max = room / 7;
    }
    if (s > max) s = max;
    return s < 1 ? 1 : s;
}
static capk_box digits(capk_app *a)
{
    capk_box r = area(a);
    capk_box b = { r.x, below_tabs(a), wide(a) ? (r.w - gap(a)) / 2 : r.w, 7 * digit_scale(a) };
    return b;
}
/* row i of buttons: under the digits (and the line under them), or right of them */
static capk_box row(capk_app *a, int i)
{
    capk_box r = area(a), d = digits(a);
    capk_box b = { d.x, d.y + d.h + capk_dp(a, 40), d.w, button_h(a) };
    if (wide(a)) { b.x = d.x + d.w + gap(a); b.y = d.y; b.w = r.x + r.w - b.x; }
    b.y += i * (button_h(a) + gap(a));
    return b;
}
static capk_box key(capk_app *a, int r, int i, int n) { return capk_cell(row(a, r), i, n, gap(a)); }

static const char *const presets[4] = { "1 MIN", "3 MIN", "5 MIN", "10 MIN" };
static const int64_t preset_ns[4] = { 60 * SEC, 180 * SEC, 300 * SEC, 600 * SEC };
static const char *const steps[2][4] = {
    { "-1 H", "+1 H", "-1 MIN", "+1 MIN" }, { "-10 MIN", "+10 MIN", "-10 S", "+10 S" },
};
static const int64_t step_ns[2][4] = {
    { -3600 * SEC, 3600 * SEC, -60 * SEC, 60 * SEC }, { -600 * SEC, 600 * SEC, -10 * SEC, 10 * SEC },
};
/* the alarm's steps: days, hours, minutes */
static const char *const alarm_steps[2][4] = {
    { "-1 DAY", "+1 DAY", "-1 H", "+1 H" }, { "-10 MIN", "+10 MIN", "-1 MIN", "+1 MIN" },
};
static const int alarm_step[2][4][3] = {
    { { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 } },
    { { 0, 0, -10 }, { 0, 0, 10 }, { 0, 0, -1 }, { 0, 0, 1 } },
};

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

/* "TODAY", "TOMORROW" or "TUE 16 DEC": the alarm's day */
static void day_text(char *out, size_t size, int64_t at)
{
    time_t a = (time_t)at, t = time(NULL);
    struct tm ta, tt;
    localtime_r(&a, &ta);
    localtime_r(&t, &tt);
    ta.tm_hour = ta.tm_min = ta.tm_sec = tt.tm_hour = tt.tm_min = tt.tm_sec = 0;
    ta.tm_isdst = tt.tm_isdst = -1;
    long days = lround((double)(mktime(&ta) - mktime(&tt)) / DAY);
    if (days == 0) snprintf(out, size, "TODAY");
    else if (days == 1) snprintf(out, size, "TOMORROW");
    else {
        localtime_r(&a, &ta);
        strftime(out, size, "%a %d %b", &ta);
        for (char *p = out; *p; p++) *p = (char)toupper((unsigned char)*p);
    }
}

/* "IN 9 H 12 MIN": how long until the alarm, in whole minutes rounded up */
static void until_text(char *out, size_t size, int64_t ns)
{
    int64_t m = ns <= 0 ? 0 : (ns + 60 * SEC - 1) / (60 * SEC);
    int d = (int)(m / (24 * 60)), h = (int)(m / 60 % 24), mm = (int)(m % 60);
    if (d) snprintf(out, size, "IN %d %s %d H", d, d == 1 ? "DAY" : "DAYS", h);
    else if (h) snprintf(out, size, "IN %d H %d MIN", h, mm);
    else snprintf(out, size, "IN %d MIN", mm);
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
#define WHITE  RGB(255, 255, 255)

/* a row's labels at one size, the largest at which the longest fits its button */
static int row_scale(capk_app *a, capk_box b, const char *const *labels, int n)
{
    int s = scale(a);
    for (int i = 0; i < n; i++)
        s = capk_text_fit(s, 1, b.w - capk_dp(a, 8), labels[i]);
    return s;
}

static void buttons(capk_app *a, capk_canvas *c, int r, const char *const *labels, int n)
{
    int s = row_scale(a, key(a, r, 0, n), labels, n);
    for (int i = 0; i < n; i++) capk_button(c, key(a, r, i, n), s, BTN, INK, labels[i]);
}

static void big(capk_canvas *c, capk_app *a, const char *text, uint32_t color)
{
    capk_box d = digits(a);
    int s = capk_text_fit(digit_scale(a), 1, d.w, text);
    capk_text(c, d.x + (d.w - capk_text_width(s, text)) / 2, d.y + (d.h - 7 * s) / 2, s, color,
              text);
}

/* a line under the digits */
static void under(capk_canvas *c, capk_app *a, const char *text, uint32_t color)
{
    capk_box d = digits(a);
    int s = capk_text_fit(scale(a), 1, d.w, text);
    capk_box b = { d.x, d.y + d.h + capk_dp(a, 8), d.w, capk_dp(a, 24) };
    capk_text_center(c, b, s, color, text);
}

/* two buttons side by side in row r: the first one bright */
static void pair(capk_app *a, capk_canvas *c, int r, const char *first, int first_dark,
                 const char *second)
{
    const char *labels[2] = { first, second };
    int s = row_scale(a, key(a, r, 0, 2), labels, 2);
    capk_button(c, key(a, r, 0, 2), s, first_dark ? INK : ACCENT, first_dark ? BG : WHITE, first);
    capk_button(c, key(a, r, 1, 2), s, BTN, INK, second);
}

static void draw_stopwatch(capk_app *a, capk_canvas *c, int64_t t)
{
    int s = scale(a), lh = CAPK_LINE * s;
    char line[64];
    fmt(line, sizeof line, sw_time(t), 1);
    big(c, a, line, INK);
    pair(a, c, 0, st.sw_running ? "STOP" : "START", st.sw_running, st.sw_running ? "LAP" : "RESET");

    /* the laps, newest first: number, the lap's own time, the total */
    capk_box r = row(a, 0);
    int y = r.y + r.h + capk_dp(a, 24), bottom = a->height - a->safe_bottom - margin(a);
    for (int i = st.nlaps - 1; i >= 0 && y + 7 * s <= bottom; i--, y += lh) {
        char split[24], total[24];
        fmt(split, sizeof split, st.laps[i] - (i ? st.laps[i - 1] : 0), 1);
        fmt(total, sizeof total, st.laps[i], 1);
        snprintf(line, sizeof line, "LAP %-2d  %s  %s", i + 1, split, total);
        capk_text(c, r.x, y, capk_text_fit(s, 1, r.w, line), i == st.nlaps - 1 ? INK : DIM, line);
    }
}

/* countdown i has ended: how long ago, flashing while it rings, and what to do */
static void draw_done(capk_app *a, capk_canvas *c, int64_t t, int i, const char *title)
{
    int s = scale(a);
    char line[64];
    int flash = ringing && due(i, t) && (t - st.cd[i].end) / (SEC / 2) % 2 == 0;
    if (flash) {
        capk_box d = digits(a);
        capk_rect(c, d.x, d.y - capk_dp(a, 16), d.w, d.h + capk_dp(a, 32), ACCENT);
    }
    snprintf(line, sizeof line, "-");
    fmt(line + 1, sizeof line - 1, t - st.cd[i].end, 0);
    big(c, a, line, flash ? WHITE : ACCENT);
    capk_text_center(c, row(a, 0), s, ACCENT, title);
    if (i == CD_ALARM) pair(a, c, 1, "STOP", 0, "SNOOZE");
    else capk_button(c, row(a, 1), s, ACCENT, WHITE, "STOP");
}

static void draw_timer(capk_app *a, capk_canvas *c, int64_t t)
{
    char line[64];
    if (TM.state == T_DONE) { draw_done(a, c, t, CD_TIMER, "TIME'S UP"); return; }

    int64_t left = TM.state == T_RUNNING ? TM.end - t : TM.state == T_PAUSED ? TM.left : TM.set;
    /* show whole seconds rounded up: the timer ends as it shows 00:00 */
    fmt(line, sizeof line, left > 0 ? (left + SEC - 1) / SEC * SEC : 0, 0);
    big(c, a, line, TM.state == T_PAUSED ? DIM : INK);

    if (TM.state != T_IDLE && TM.set > 0) {            /* how much is left */
        capk_box d = digits(a);
        int h = capk_dp(a, 6), y = d.y + d.h + capk_dp(a, 16);
        int w = (int)((double)d.w * (double)(left < 0 ? 0 : left) / (double)TM.set);
        capk_rect(c, d.x, y, d.w, h, BTN);
        capk_rect(c, d.x, y, w, h, ACCENT);
    }

    int r0 = 0;
    if (TM.state == T_IDLE) {
        buttons(a, c, 0, presets, 4);
        buttons(a, c, 1, steps[0], 4);
        buttons(a, c, 2, steps[1], 4);
        r0 = 3;
    }
    pair(a, c, r0, TM.state == T_RUNNING ? "PAUSE" : TM.state == T_PAUSED ? "RESUME" : "START",
         TM.state == T_RUNNING, "RESET");
}

static void draw_alarm(capk_app *a, capk_canvas *c, int64_t t)
{
    char hm[8], day[24], until[32], line[64];
    if (AL.state == T_IDLE) alarm_next();     /* its time passed while shown: the next day's */
    clock_text(hm, sizeof hm, AL.at);
    if (AL.state == T_DONE) {
        snprintf(line, sizeof line, "ALARM %s", hm);
        draw_done(a, c, t, CD_ALARM, line);
        return;
    }
    big(c, a, hm, AL.state == T_RUNNING ? ACCENT : INK);
    day_text(day, sizeof day, AL.at);
    until_text(until, sizeof until, AL.state == T_RUNNING ? AL.end - t : AL.at * SEC - wall());
    snprintf(line, sizeof line, "%s  %s", day, until);
    under(c, a, line, AL.state == T_RUNNING ? INK : DIM);
    if (AL.state == T_RUNNING) {
        capk_button(c, row(a, 0), scale(a), INK, BG, "CANCEL");
        return;
    }
    buttons(a, c, 0, alarm_steps[0], 4);
    buttons(a, c, 1, alarm_steps[1], 4);
    pair(a, c, 2, "SET", 0, "RESET");
}

void app_draw(capk_app *a, capk_canvas *c)
{
    int64_t t = now();
    int s = row_scale(a, tab(a, 0), tab_name, NTABS);
    pal = a->dark ? &dark : &light;
    capk_clear(c, BG);
    for (int i = 0; i < NTABS; i++) {
        int on = st.tab == i;
        capk_button(c, tab(a, i), s, on ? INK : BTN, on ? BG : INK, tab_name[i]);
    }
    capk_theme_button(c, a, theme_box(a), scale(a), BTN, INK);
    if (st.tab == TAB_STOPWATCH) draw_stopwatch(a, c, t);
    else if (st.tab == TAB_TIMER) draw_timer(a, c, t);
    else draw_alarm(a, c, t);
    /* redraw every frame only while something on screen moves; the alarm's "in" line, once a
       second */
    int moving = st.tab == TAB_STOPWATCH ? st.sw_running
               : st.tab == TAB_TIMER ? TM.state == T_RUNNING || TM.state == T_DONE
               : AL.state == T_DONE;
    capk_animate(a, moving);
    tick(st.tab == TAB_ALARM && AL.state != T_DONE);
}

/* ------------------------------------------------------------------ input */

static int hit(capk_box b, float x, float y) { return capk_inside(b, x, y); }

static void tap_timer(capk_app *a, float x, float y)
{
    if (TM.state == T_DONE) {
        if (hit(row(a, 1), x, y)) cd_reset(CD_TIMER);
        return;
    }
    int r0 = 0;
    if (TM.state == T_IDLE) {
        for (int i = 0; i < 4; i++) {
            if (hit(key(a, 0, i, 4), x, y)) {
                TM.set = 0;
                t_add(preset_ns[i]);
            }
            for (int r = 0; r < 2; r++)
                if (hit(key(a, 1 + r, i, 4), x, y)) t_add(step_ns[r][i]);
        }
        r0 = 3;
    }
    if (hit(key(a, r0, 0, 2), x, y)) t_start_pause();
    else if (hit(key(a, r0, 1, 2), x, y)) cd_reset(CD_TIMER);
}

static void tap_alarm(capk_app *a, float x, float y)
{
    if (AL.state == T_DONE) {
        if (hit(key(a, 1, 0, 2), x, y)) cd_reset(CD_ALARM);
        else if (hit(key(a, 1, 1, 2), x, y)) alarm_snooze();
        return;
    }
    if (AL.state == T_RUNNING) {
        if (hit(row(a, 0), x, y)) { cd_reset(CD_ALARM); LOGI("timer: alarm cancelled"); }
        return;
    }
    for (int r = 0; r < 2; r++)
        for (int i = 0; i < 4; i++)
            if (hit(key(a, r, i, 4), x, y)) {
                const int *d = alarm_step[r][i];
                alarm_move(d[0], d[1], d[2]);
                save();
            }
    if (hit(key(a, 2, 0, 2), x, y)) alarm_set();
    else if (hit(key(a, 2, 1, 2), x, y)) alarm_from_now();
}

static void tap(capk_app *a, float x, float y)
{
    if (hit(theme_box(a), x, y)) { capk_set_theme(a, a->theme + 1); return; }
    for (int i = 0; i < NTABS; i++)
        if (hit(tab(a, i), x, y)) { st.tab = i; save(); return; }
    if (st.tab == TAB_STOPWATCH) {
        if (hit(key(a, 0, 0, 2), x, y)) sw_start_stop();
        else if (hit(key(a, 0, 1, 2), x, y)) sw_lap_reset();
    } else if (st.tab == TAB_TIMER) {
        tap_timer(a, x, y);
    } else {
        tap_alarm(a, x, y);
    }
}

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        /* a hardware keyboard: space starts and stops (sets and cancels the alarm), L laps,
           R resets, tab switches */
        if (AKeyEvent_getAction(e) != AKEY_EVENT_ACTION_DOWN) return 0;
        switch (AKeyEvent_getKeyCode(e)) {
        case AKEYCODE_SPACE:
            if (st.tab == TAB_STOPWATCH) sw_start_stop();
            else if (st.tab == TAB_TIMER) {
                if (TM.state == T_DONE) cd_reset(CD_TIMER);
                else t_start_pause();
            } else if (AL.state == T_IDLE) alarm_set();
            else cd_reset(CD_ALARM);
            break;
        case AKEYCODE_L: if (st.tab == TAB_STOPWATCH && st.sw_running) sw_lap_reset(); break;
        case AKEYCODE_R:
            if (st.tab == TAB_TIMER) cd_reset(CD_TIMER);
            else if (st.tab == TAB_ALARM) { if (AL.state == T_IDLE) alarm_from_now(); }
            else if (!st.sw_running) sw_lap_reset();
            break;
        case AKEYCODE_TAB: st.tab = (st.tab + 1) % NTABS; save(); break;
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

static int timer_fd(ALooper_callbackFunc cb, void *data)
{
    int fd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd < 0) { LOGE("timer: timerfd_create failed"); return -1; }
    ALooper_addFd(ALooper_forThread(), fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, cb, data);
    return fd;
}

void app_init(capk_app *a)
{
    app = a;
    capk_on_lifecycle(on_life);
    if (ring_fd < 0) {                  /* once per process: app_init runs at each onCreate */
        for (int i = 0; i < NCD; i++) end_fd[i] = timer_fd(on_end, (void *)(intptr_t)i);
        ring_fd = timer_fd(on_ring_tick, NULL);
        tick_fd = timer_fd(on_tick, NULL);
    }
    int64_t t = now();
    if (capk_load_into(a, "timer.dat", &st, sizeof st) && st.magic == MAGIC) {
        if (st.saved_at > t) {          /* rebooted: CLOCK_BOOTTIME started again */
            LOGI("timer: the device restarted; stopping the stopwatch and the timer");
            if (st.sw_running) { st.sw_stopped = st.saved_at - st.sw_start; st.sw_running = 0; }
            if (TM.state == T_RUNNING) {
                TM.left = TM.end - st.saved_at;
                TM.state = T_PAUSED;
            }
            if (TM.state == T_DONE) TM.state = T_IDLE;
            save();
        }
        LOGI("timer: restored: stopwatch %s, timer state %d, alarm state %d",
             st.sw_running ? "running" : "stopped", (int)TM.state, (int)AL.state);
    } else {
        memset(&st, 0, sizeof st);
        st.magic = MAGIC;
        TM.set = 5 * 60 * SEC;
        AL.at = (time(NULL) / 60 + 1) * 60;
    }
    alarm_sync();                       /* the alarm's instant, after a reboot too */
    for (int i = 0; i < NCD; i++) {
        if (st.cd[i].state == T_RUNNING && t >= st.cd[i].end) expire(i);   /* ended meanwhile */
        else if (st.cd[i].state == T_DONE) capk_lock_screen(a, 1);   /* opened by the alert */
    }
    if (a->activity) ring(any_due(t));  /* started by the alarm: the alert rings, not the app */
}
