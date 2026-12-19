#include "sounds.h"
#include <math.h>
#include <string.h>

#define BLOCK 64                        /* frames: what moves slowly is worked out once for each */
#define TURN 6.2831853f

/* each sound's loudness at level 1 (RMS, of 1); SCALE brings what its function makes to RMS 1. About even to the ear, which
   hears little of brown's and the fan's deep half, and all of white's hiss */
static const float LOUD[SOUNDS] = { 0.07f, 0.11f, 0.18f, 0.08f, 0.08f, 0.09f, 0.09f, 0.12f };
#define LOUDEST 0.18f
static const float SCALE[SOUNDS] = { 1, 0.607f, 36.9f, 2.06f, 7.35f, 3.92f, 4.5f, 5.12f };

/* ------------------------------------------------------------------ random numbers */

void sounds_seed(sounds *s, uint64_t seed)
{
    memset(s, 0, sizeof *s);
    s->seed = seed ? seed : 1;
}

static uint64_t next(sounds *s)                         /* xorshift64: comes round after 2^64 */
{
    uint64_t x = s->seed;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return s->seed = x;
}
static float any(sounds *s) { return (float)(next(s) >> 40) * 0x1p-24f; }              /* 0..1 */
static float between(sounds *s, float lo, float hi) { return lo + (hi - lo) * any(s); }
/* white noise of RMS 1 at 48 kHz, independent left and right. A higher rate spreads it over more frequencies:
   it is louder by as much, so that those heard stay as loud */
static void white(sounds *s, float *l, float *r)
{
    uint64_t x = next(s);
    *l = (float)(int32_t)(x >> 32) * s->unit;
    *r = (float)(int32_t)x * s->unit;
}

/* ------------------------------------------------------------------ filters */

/* how far a one-pole filter at hz goes towards its input with each sample */
static float step(const sounds *s, float hz) { return 1 - expf(-TURN * hz / (float)s->rate); }
static float low(float *y, float x, float k) { return *y += k * (x - *y); }
static float high(float *y, float x, float k) { return x - low(y, x, k); }

/* a band around a frequency; g = tan(pi hz / rate), k = 1 / Q. It may move while it runs */
static float band(svf *f, float x, float g, float k)
{
    float a = 1 / (1 + g * (g + k));
    float v1 = a * (f->b1 + g * (x - f->b2)), v2 = f->b2 + g * v1;
    f->b1 = 2 * v1 - f->b1;
    f->b2 = 2 * v2 - f->b2;
    return k * v1;
}
static float tune(const sounds *s, float hz) { return tanf(TURN / 2 * fminf(hz / (float)s->rate, 0.45f)); }

/* white to pink, 3 dB less with each octave: poles and zeros by turns, evenly spaced to the ear. A pole
   bends the line down by 6 dB an octave and a zero straightens it, so it goes down by half of that */
static void pink_setup(sounds *s)
{
    float hz = 14;
    for (int i = 0; i < POLES; i++, hz *= 3) {
        s->pole[i] = expf(-TURN * hz / (float)s->rate);
        s->zero[i] = expf(-TURN * hz * 1.7320508f / (float)s->rate);
    }
}
static float pink(const sounds *s, float *px, float *py, float x)
{
    for (int i = 0; i < POLES; i++) {
        float y = x - s->zero[i] * px[i] + s->pole[i] * py[i];
        px[i] = x;
        x = py[i] = y;
    }
    return x;
}

/* ------------------------------------------------------------------ drops and bubbles: short tones that die away */

static void strike(sounds *s, ping *all, float hz, float secs, float amp, float rise)
{
    ping *p = NULL;
    for (int i = 0; i < PINGS && !p; i++) if (all[i].blocks == 0) p = &all[i];
    if (!p) return;
    float side = between(s, 0.1f, 0.9f);
    *p = (ping){ .re = amp, .turn = TURN * hz / (float)s->rate, .rise = rise / (float)s->rate,
                 .fall = expf(-1 / (secs * (float)s->rate)), .left = sqrtf(1 - side), .right = sqrtf(side),
                 /* until it is lost among the others */
                 .blocks = 1 + (int)(secs * logf(amp / 0.003f) * (float)s->rate / BLOCK) };
}
static void ring(ping *all, float (*out)[2], int n)
{
    for (int i = 0; i < PINGS; i++) {
        ping *p = &all[i];
        if (p->blocks == 0) continue;
        /* a point that goes round and inwards at once */
        float c = p->fall * cosf(p->turn), d = p->fall * sinf(p->turn), re = p->re, im = p->im;
        float left = p->left, right = p->right;
        for (int k = 0; k < n; k++) {
            float x = re * c - im * d;
            im = re * d + im * c;
            re = x;
            out[k][0] += left * im;
            out[k][1] += right * im;
        }
        p->re = re;
        p->im = im;
        p->turn *= 1 + p->rise * (float)n;
        p->blocks--;
    }
}
/* whether one of so many a second comes in a block of n frames */
static int due(sounds *s, float a_second, int n) { return any(s) < a_second * (float)n / (float)s->rate; }

/* ------------------------------------------------------------------ the sounds: n frames each, added to 0 */

typedef float frame[2];

static void play_white(sounds *s, frame *out, int n)
{
    for (int i = 0; i < n; i++) white(s, &out[i][0], &out[i][1]);
}

static void play_pink(sounds *s, frame *out, int n)
{
    for (int i = 0; i < n; i++) {
        float x[2];
        white(s, &x[0], &x[1]);
        for (int c = 0; c < 2; c++) out[i][c] = pink(s, s->pink_x[c], s->pink_y[c], x[c]);
    }
}

/* 6 dB less with each octave, down to where a speaker gives up */
static void play_brown(sounds *s, frame *out, int n)
{
    float k = step(s, 30);
    for (int i = 0; i < n; i++) {
        float x[2];
        white(s, &x[0], &x[1]);
        for (int c = 0; c < 2; c++) {
            float *b = s->brown[c];
            out[i][c] = high(&b[2], high(&b[1], low(&b[0], x[c], k), k), k);
        }
    }
}

/* the hiss of far drops, which comes and goes a little, and near ones */
static void play_rain(sounds *s, frame *out, int n)
{
    if (due(s, 0.4f, n)) s->shower_to = between(s, -0.25f, 0.25f);
    s->shower += (s->shower_to - s->shower) * (float)n / (1.5f * (float)s->rate);
    float lo = step(s, 900), hi = step(s, 6500), deep = step(s, 350), amp = 1 + s->shower;
    for (int i = 0; i < n; i++) {
        float x[2];
        white(s, &x[0], &x[1]);
        for (int c = 0; c < 2; c++) {
            float *b = s->rain[c], y = low(&b[1], low(&b[0], x[c], hi), hi);
            out[i][c] = amp * (high(&b[2], y, lo) + 0.9f * low(&s->rain_low[c], x[c], deep));
        }
    }
    for (int i = 0; i < 2; i++) {
        if (!due(s, 45 * amp, n)) continue;
        float u = any(s), hz = 1400 * powf(2, 2 * any(s));
        strike(s, s->drop, hz, between(s, 0.0015f, 0.006f), 0.2f + 2.6f * u * u * u * u, 0);
    }
    ring(s->drop, out, n);
}

/* two swells in turn: each rises, breaks, louder and brighter at once, and runs out over the sand */
static void play_waves(sounds *s, frame *out, int n)
{
    float far = step(s, 160), sub = step(s, 40);
    for (int w = 0; w < 2; w++) {
        if (s->wave[w].secs == 0 || s->wave[w].t >= s->wave[w].secs) {
            /* the second starts half way through the first */
            s->wave[w].t = s->wave[w].secs == 0 ? (float)w * 5.5f : 0;
            s->wave[w].secs = between(s, 9, 14);
            s->wave[w].size = between(s, 0.55f, 1);
            s->wave[w].pan = between(s, 0.25f, 0.75f);
        }
        float u = s->wave[w].t / s->wave[w].secs, e;
        if (u < 0.35f) { e = u / 0.35f; e = e * e * (3 - 2 * e); e *= e; }
        else { e = 1 - (u - 0.35f) / 0.65f; e = e * e; }
        s->wave[w].t += (float)n / (float)s->rate;
        e *= s->wave[w].size;
        float k = step(s, 260 * powf(2, 4.4f * e)), from = s->wave[w].env, by = (e - from) / (float)n;
        float side[2] = { sqrtf(2 * (1 - s->wave[w].pan)), sqrtf(2 * s->wave[w].pan) };
        s->wave[w].env = e;
        for (int i = 0; i < n; i++) {
            float x[2], g = from + by * (float)i;
            white(s, &x[0], &x[1]);
            for (int c = 0; c < 2; c++) {
                float *b = s->wave[w].low[c];
                out[i][c] += side[c] * g * low(&b[1], low(&b[0], x[c], k), k);
            }
        }
    }
    for (int i = 0; i < n; i++) {
        float x[2];
        white(s, &x[0], &x[1]);
        for (int c = 0; c < 2; c++) out[i][c] += 0.5f * high(&s->surf[c][1], low(&s->surf[c][0], x[c], far), sub);
    }
}

/* A bubble in water rings at a pitch that its size sets, rising as it nears the surface, and the higher the
   sooner it dies away (van den Doel, "Physically based models for liquid sounds", 2005) */
static void play_stream(sounds *s, frame *out, int n)
{
    float hi = step(s, 1500), lo = step(s, 350);
    for (int i = 0; i < n; i++) {
        float x[2];
        white(s, &x[0], &x[1]);
        for (int c = 0; c < 2; c++) out[i][c] = 0.5f * high(&s->brook[c][1], low(&s->brook[c][0], x[c], hi), lo);
    }
    for (int i = 0; i < 2; i++) {
        if (!due(s, 40, n)) continue;
        float u = any(s), v = any(s), hz = 380 * powf(2, 2.4f * v);
        float dies = 0.043f * hz + 0.0014f * hz * sqrtf(hz);
        strike(s, s->bubble, hz, 1 / dies, (0.1f + 1.5f * u * u * u) * (1 - 0.5f * v), between(s, 0, 0.12f) * dies);
    }
    ring(s->bubble, out, n);
}

/* a band of noise that a gust makes louder and higher, and in a strong one a whistle */
static void play_wind(sounds *s, frame *out, int n)
{
    float secs = (float)n / (float)s->rate;
    if ((s->gust_for -= secs) <= 0) {
        s->gust_for = between(s, 1.5f, 6);
        s->gust_to = any(s);
    }
    s->gust_mid += (s->gust_to - s->gust_mid) * secs / 1.1f;
    s->gust += (s->gust_mid - s->gust) * secs / 0.7f;
    float g = s->gust, hz = 170 * powf(2, 2.1f * g);
    float body = tune(s, hz), thin = tune(s, hz * 2.6f);
    float amp = 0.6f + 2.2f * g * g, w = 1.6f * g * g * g;
    float a = s->wind_amp, b = s->whistle_amp, da = (amp - a) / (float)n, db = (w - b) / (float)n;
    for (int i = 0; i < n; i++) {
        float x[2];
        white(s, &x[0], &x[1]);
        a += da;
        b += db;
        /* the whistle is one thing, in one place; the rest is all around */
        float one = b * band(&s->whistle[0], x[0], thin, 0.06f);
        for (int c = 0; c < 2; c++) out[i][c] = a * band(&s->wind[c], x[c], body, 0.9f) + one;
    }
    s->wind_amp = amp;
    s->whistle_amp = w;
}

/* air, chopped a little by the blades, and their hum */
static void play_fan(sounds *s, frame *out, int n)
{
    if (due(s, 0.5f, n)) s->drift_to = between(s, -1, 1);
    s->drift += (s->drift_to - s->drift) * (float)n / (2 * (float)s->rate);
    float turn = (92 + 0.5f * s->drift) / (float)s->rate;       /* blades a second */
    float k = step(s, 420), hiss = step(s, 3500), sub = step(s, 50);
    /* the hum: a point that goes round, and the sines of two and three times its angle */
    float co = cosf(TURN * s->hum), si = sinf(TURN * s->hum), c1 = cosf(TURN * turn), s1 = sinf(TURN * turn);
    float chop = 1 + 0.06f * sinf(TURN * s->blade), by;
    s->hum += turn * (float)n;
    s->hum -= floorf(s->hum);
    s->blade += turn / 5 * (float)n;
    s->blade -= floorf(s->blade);
    by = (1 + 0.06f * sinf(TURN * s->blade) - chop) / (float)n;
    for (int i = 0; i < n; i++) {
        float x[2], was = co;
        white(s, &x[0], &x[1]);
        float hum = si * (0.05f + 0.07f * co + 0.012f * (3 - 4 * si * si));
        co = co * c1 - si * s1;
        si = si * c1 + was * s1;
        chop += by;
        for (int c = 0; c < 2; c++) {
            float *b = s->fan[c], y = low(&b[0], x[c], k);
            out[i][c] = chop * high(&b[2], y, sub) + 0.10f * low(&b[1], x[c], hiss) + hum;
        }
    }
}

/* ------------------------------------------------------------------ all together */

static void (*const PLAY[SOUNDS])(sounds *, frame *, int) = {
    play_white, play_pink, play_brown, play_rain, play_waves, play_stream, play_wind, play_fan
};

/* as it is up to 0.7, and never past 1 */
static float soft(float x)
{
    float a = fabsf(x);
    if (a < 0.7f) return x;
    a = 0.7f + 0.3f * tanhf((a - 0.7f) / 0.3f);
    return x < 0 ? -a : a;
}

void sounds_fill(sounds *s, const float level[SOUNDS], float master, float *out, int frames, int channels, int rate)
{
    if (rate != s->rate) {
        s->rate = rate;
        s->unit = sqrtf(3 * (float)rate / 48000) * 0x1p-31f;
        pink_setup(s);
    }
    /* the louder curve suits the ear: half way up the slider sounds about half as loud */
    float want[SOUNDS], power = 0;
    for (int i = 0; i < SOUNDS; i++) {
        want[i] = LOUD[i] * level[i] * level[i];
        power += want[i] * want[i];
    }
    float all = power > LOUDEST * LOUDEST ? LOUDEST / sqrtf(power) : 1;
    for (int at = 0; at < frames; at += BLOCK) {
        int n = frames - at < BLOCK ? frames - at : BLOCK;
        float secs = (float)n / (float)rate, near = 1 - expf(-secs / 0.08f);
        frame mix[BLOCK], one[BLOCK];
        memset(mix, 0, sizeof mix);
        for (int i = 0; i < SOUNDS; i++) {
            float g = s->gain[i], to = want[i] * all;
            if (g == 0 && to == 0) continue;
            float then = g + (to - g) * near;
            if (to == 0 && then < 1e-5f) then = 0;
            s->gain[i] = then;
            memset(one, 0, sizeof one);
            PLAY[i](s, one, n);
            float scale = SCALE[i], by = (then - g) / (float)n;
            for (int k = 0; k < n; k++, g += by)
                for (int c = 0; c < 2; c++) mix[k][c] += g * scale * one[k][c];
        }
        /* up from silence within a second, down to it within 0.3 */
        float m = s->master, d = master - m;
        d = fminf(fmaxf(d, -secs / 0.3f), secs);
        s->master = m + d;
        d /= (float)n;
        for (int k = 0; k < n; k++, m += d)
            for (int c = 0; c < channels; c++) out[(at + k) * channels + c] = c < 2 ? soft(m * mix[k][c]) : 0;
    }
}
