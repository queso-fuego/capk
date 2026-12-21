/* tuner: listens through the microphone (capk_audio_record) and shows the note it hears, how
 * far off it is in cents, the level and the waveform.
 *
 * The microphone's samples come on AAudio's thread into a ring buffer; each frame the main
 * thread copies the newest 2048 of them and finds the pitch with the normalized square
 * difference function (McLeod and Wyvill's method): how alike the sound is to itself shifted
 * by each lag, the first strong peak being the period. */
#include "capk.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define MIC "android.permission.RECORD_AUDIO"

/* ------------------------------------------------------------------ the microphone */

#define RING 8192                       /* samples, a power of two */
#define WIN 2048                        /* samples looked at each frame: 43 ms at 48 kHz */
static float ring[RING];
static uint32_t written;                /* samples ever written: the audio thread's */
static int mic_rate;                    /* the stream's rate, 0 before the first samples */

static void take(void *user, const float *in, int frames, int channels, int rate)
{
    (void)user;
    uint32_t w = written;               /* only this thread writes it */
    for (int i = 0; i < frames; i++) ring[(w + (uint32_t)i) & (RING - 1)] = in[i * channels];
    PUT(&mic_rate, rate);
    PUT(&written, w + (uint32_t)frames);
}

/* ------------------------------------------------------------------ the pitch */

static float win[WIN];                  /* the newest samples, oldest first */
static float half[WIN / 2];             /* the same at half the rate, if that is 16 kHz+ */

typedef struct {
    float hz;                           /* 0: no clear pitch */
    float db;                           /* the level, dBFS */
} heard;

/* the pitch of x (n samples at rate), 50 to 1400 Hz, or 0 if no clear one */
static float pitch(const float *x, int n, int rate)
{
    static float nsdf[WIN / 2];
    int lo = rate / 1400, hi = rate / 50;
    if (hi > n / 2) hi = n / 2;
    /* from lag 1: the stretch around lag 0, which is skipped below, must be the first */
    for (int t = 1; t < hi; t++) {
        float ac = 0, m = 0;
        for (int j = 0; j + t < n; j++) {
            ac += x[j] * x[j + t];
            m += x[j] * x[j] + x[j + t] * x[j + t];
        }
        nsdf[t] = m > 0 ? 2 * ac / m : 0;
    }
    /* the highest point of each positive stretch after the first dip below zero; the first
       of them within 90% of the highest is the period, shorter ones being its harmonics */
    float best = 0;
    int peaks[64], np = 0, t = 1;
    while (t < hi && nsdf[t] > 0) t++;
    while (t < hi && np < 64) {
        while (t < hi && nsdf[t] <= 0) t++;
        int top = t;
        while (t < hi && nsdf[t] > 0) { if (nsdf[t] > nsdf[top]) top = t; t++; }
        if (top >= lo && top + 1 < hi) {
            peaks[np++] = top;
            if (nsdf[top] > best) best = nsdf[top];
        }
    }
    if (best < 0.8f) return 0;
    for (int i = 0; i < np; i++) {
        int p = peaks[i];
        if (nsdf[p] < 0.9f * best) continue;
        /* between samples: the top of the parabola through the peak and its neighbours */
        float a = nsdf[p - 1], b = nsdf[p], c = nsdf[p + 1], d = a - 2 * b + c;
        float shift = d != 0 ? 0.5f * (a - c) / d : 0;
        return (float)rate / ((float)p + shift);
    }
    return 0;
}

static heard listen(void)
{
    heard h = { 0, -99 };
    int rate = GET(&mic_rate);
    uint32_t w = GET(&written);
    if (!rate || w < WIN) return h;
    for (int i = 0; i < WIN; i++) win[i] = ring[(w - WIN + (uint32_t)i) & (RING - 1)];
    double sum = 0;
    for (int i = 0; i < WIN; i++) sum += (double)win[i] * win[i];
    float rms = (float)sqrt(sum / WIN);
    h.db = rms > 1e-5f ? 20 * log10f(rms) : -99;
    if (h.db < -55) return h;                           /* silence: no pitch */
    /* half of 32 kHz or more is plenty for 1400 Hz, and a quarter of the work */
    if (rate < 32000) {
        h.hz = pitch(win, WIN, rate);
        return h;
    }
    for (int i = 0; i < WIN / 2; i++) half[i] = 0.5f * (win[2 * i] + win[2 * i + 1]);
    h.hz = pitch(half, WIN / 2, rate / 2);
    return h;
}

/* ------------------------------------------------------------------ notes */

static const char *const names[12] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

/* the nearest note (MIDI number) and how far hz is from it, in cents */
static int note_of(float hz, float *cents)
{
    float m = 69 + 12 * log2f(hz / 440);
    int n = (int)lroundf(m);
    *cents = (m - (float)n) * 100;
    return n;
}

static void note_name(char *out, size_t size, int n)
{
    snprintf(out, size, "%s%d", names[(n % 12 + 12) % 12], n / 12 - 1);
}

/* ------------------------------------------------------------------ state */

static capk_app *app;
static int allowed;                     /* holds the RECORD_AUDIO permission */
static heard now;
static int note = -1, held, logged = -1, lost;   /* the note shown, frames it held, ... */
static float needle;                    /* the needle's cents, eased toward the measure */

static void on_lifecycle(int resumed)
{
    if (!resumed) {
        LOGI("tuner: paused after %u samples", (unsigned)GET(&written));
        return;
    }
    allowed = capk_permission(app, MIC, 0);
    if (allowed) LOGI("tuner: listening");
    else LOGI("tuner: no microphone permission");
}

void app_init(capk_app *a)
{
    app = a;
    capk_on_lifecycle(on_lifecycle);
    int r = capk_audio_record(a, 1, take, NULL);
    if (r < 0) LOGE("tuner: no microphone stream");
}

/* follow what is heard: the note to show, and the log line a test waits for */
static void track(void)
{
    now = listen();
    float cents;
    int n = now.hz > 0 ? note_of(now.hz, &cents) : -1;
    if (n < 0) {
        if (++lost > 30) { note = -1; logged = -1; }    /* half a second: let it go */
        return;
    }
    lost = 0;
    held = n == note ? held + 1 : 1;
    if (n != note) needle = cents;
    note = n;
    needle += (cents - needle) * 0.3f;
    if (held == 8 && note != logged) {
        char name[8];
        note_name(name, sizeof name, note);
        LOGI("tuner: heard %s, %.1f Hz, %+d cents", name, (double)now.hz, (int)lroundf(cents));
        logged = note;
    }
}

/* ------------------------------------------------------------------ drawing */

/* the colors, light and dark */
typedef struct { uint32_t bg, ink, dim, key, good, off, wave, rule; } palette;
static const palette light = {
    RGB(242, 244, 246), RGB(24, 30, 40), RGB(120, 128, 140), RGB(218, 224, 232),
    RGB(30, 160, 90), RGB(230, 120, 30), RGB(40, 110, 200), RGB(200, 206, 214),
};
static const palette dark = {
    RGB(16, 20, 26), RGB(232, 236, 240), RGB(120, 130, 145), RGB(40, 46, 56),
    RGB(70, 210, 130), RGB(250, 150, 60), RGB(90, 160, 250), RGB(52, 60, 72),
};

static int scale(capk_app *a) { return capk_dp(a, 2.5f); }

typedef struct { capk_box bar, theme, note, meter, info, level, wave, allow; } layout;

static layout lay(capk_app *a)
{
    layout L;
    int g = capk_dp(a, 12);
    capk_box S = capk_inset(capk_safe(a), capk_dp(a, 16));
    int bh = capk_dp(a, 48), tw = CAPK_THEME_W * scale(a) * 3 / 4;
    L.bar = (capk_box){ S.x, S.y, S.w, bh };
    L.theme = (capk_box){ S.x + S.w - tw, S.y, tw, bh };
    int y = S.y + bh + g, h = S.y + S.h - y;
    L.note = (capk_box){ S.x, y, S.w, h * 28 / 100 };
    y += L.note.h + g;
    L.meter = (capk_box){ S.x, y, S.w, h * 10 / 100 };
    y += L.meter.h + g / 2;
    L.info = (capk_box){ S.x, y, S.w, 9 * scale(a) };
    y += L.info.h + g;
    L.level = (capk_box){ S.x, y, S.w, capk_dp(a, 10) };
    y += L.level.h + g;
    L.wave = (capk_box){ S.x, y, S.w, S.y + S.h - y };
    L.allow = (capk_box){ S.x + S.w / 4, S.y + S.h / 2, S.w / 2, capk_dp(a, 56) };
    return L;
}

/* cents -50..+50 across the box */
static int cents_x(capk_box m, float c)
{
    if (c < -50) c = -50;
    if (c > 50) c = 50;
    return m.x + (int)((c + 50) / 100 * (float)(m.w - 1));
}

static void draw_meter(capk_canvas *c, capk_app *a, const palette *p, capk_box m)
{
    int thin = capk_dp(a, 1.5f), thick = capk_dp(a, 3);
    for (int k = -50; k <= 50; k += 10) {
        int big = k == 0 || k == 50 || k == -50, h = big ? m.h : m.h / 2;
        int w = k == 0 ? thick : thin;
        capk_rect(c, cents_x(m, (float)k) - w / 2, m.y + (m.h - h) / 2, w, h, k ? p->rule : p->dim);
    }
    if (note < 0) return;
    int good = fabsf(needle) <= 5, w = capk_dp(a, 6);
    capk_rect(c, cents_x(m, needle) - w / 2, m.y, w, m.h,
              now.hz <= 0 ? p->dim : good ? p->good : p->off);
}

static void draw_wave(capk_canvas *c, capk_app *a, const palette *p, capk_box b)
{
    capk_rect(c, b.x, b.y + b.h / 2, b.w, 1, p->rule);
    int rate = GET(&mic_rate);
    if (!rate || GET(&written) < WIN) return;
    /* start at a rising zero crossing, so a steady sound stands still; show 20 ms */
    int n = rate / 50, start = 0;
    if (n > WIN / 2) n = WIN / 2;
    for (int i = 1; i < WIN - n; i++)
        if (win[i - 1] < 0 && win[i] >= 0) { start = i; break; }
    float peak = 0.05f;
    for (int i = 0; i < n; i++) if (fabsf(win[start + i]) > peak) peak = fabsf(win[start + i]);
    float gain = 0.45f * (float)b.h / peak;
    int px = b.x, py = b.y + b.h / 2, t = capk_dp(a, 2);
    for (int i = 1; i < n; i++) {
        int x = b.x + (int)((long)i * (b.w - 1) / (n - 1));
        int y = b.y + b.h / 2 - (int)(win[start + i] * gain);
        capk_line(c, px, py, x, y, t, p->wave);
        px = x;
        py = y;
    }
}

/* the note's letter large, its octave half as large beside it */
static void draw_note(capk_canvas *c, capk_app *a, const palette *p, capk_box b)
{
    int max = capk_dp(a, 28), ns = b.h / 7 < max ? b.h / 7 : max;
    ns = capk_text_fit(ns, 1, b.w * 2 / 3, "C#");
    if (note < 0) {
        capk_text_center(c, b, ns, p->dim, "-");
        return;
    }
    char oct[8];
    const char *name = names[(note % 12 + 12) % 12];
    snprintf(oct, sizeof oct, "%d", note / 12 - 1);
    int os = ns / 2, w = capk_text_width(ns, name) + ns + capk_text_width(os, oct);
    int x = b.x + (b.w - w) / 2, y = b.y + (b.h - 7 * ns) / 2;
    capk_text(c, x, y, ns, now.hz > 0 ? p->ink : p->dim, name);   /* dim: held over */
    capk_text(c, x + capk_text_width(ns, name) + ns, y + 7 * (ns - os), os, p->dim, oct);
}

void app_draw(capk_app *a, capk_canvas *c)
{
    const palette *p = a->dark ? &dark : &light;
    layout L = lay(a);
    int s = scale(a);
    capk_clear(c, p->bg);
    capk_text(c, L.bar.x, L.bar.y + (L.bar.h - 7 * s) / 2, s, p->ink, "TUNER");
    capk_theme_button(c, a, L.theme, s, p->key, p->ink);

    if (!allowed) {
        capk_box t = { L.bar.x, L.allow.y - 30 * s, L.bar.w, 7 * s };
        int ts = capk_text_fit(s, 1, t.w, "THE MICROPHONE IS OFF");
        capk_text_center(c, t, ts, p->ink, "THE MICROPHONE IS OFF");
        t.y += 12 * s;
        capk_text_center(c, t, capk_text_fit(s, 1, t.w, "ALLOW IT TO LISTEN"), p->dim,
                         "ALLOW IT TO LISTEN");
        capk_button(c, L.allow, s, p->key, p->ink, "ALLOW");
        capk_animate(a, 0);
        return;
    }

    track();
    draw_note(c, a, p, L.note);
    if (note < 0) capk_access(c, L.note, CAPK_TEXT, "No note is heard");
    draw_meter(c, a, p, L.meter);
    char line[32];

    if (note >= 0 && now.hz > 0) {
        snprintf(line, sizeof line, "%.1f HZ", (double)now.hz);
        capk_text(c, L.info.x, L.info.y, s, p->ink, line);
        snprintf(line, sizeof line, "%+d CENTS", (int)lroundf(needle));
        capk_text_right(c, L.info, s, p->dim, line);
    } else {
        capk_text(c, L.info.x, L.info.y, s, p->dim, "-50");
        capk_text_right(c, L.info, s, p->dim, "+50");
        capk_access(c, L.info, CAPK_TEXT, "From 50 cents flat to 50 cents sharp");
    }

    float f = (now.db + 60) / 60;                       /* -60 to 0 dBFS */
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    capk_rect(c, L.level.x, L.level.y, L.level.w, L.level.h, p->key);
    capk_rect(c, L.level.x, L.level.y, (int)(f * (float)L.level.w), L.level.h,
              now.db > -3 ? p->off : p->good);
    draw_wave(c, a, p, L.wave);
    capk_animate(a, 1);
}

/* ------------------------------------------------------------------ input */

int app_input(capk_app *a, const AInputEvent *e)
{
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if ((AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK) != AMOTION_EVENT_ACTION_DOWN)
        return 1;
    float x = AMotionEvent_getX(e, 0), y = AMotionEvent_getY(e, 0);
    layout L = lay(a);
    if (capk_inside(L.theme, x, y)) capk_set_theme(a, a->theme + 1);
    else if (!allowed && capk_inside(L.allow, x, y)) capk_permission(a, MIC, 1);
    return 1;
}
