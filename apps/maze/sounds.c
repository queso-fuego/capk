/* maze's sounds: see sounds.h. Wood that is knocked on and bells are a few sines that die away, each
 * at its own speed; rolling is noise, deeper and quieter the slower it is. */
#include "sounds.h"
#include <math.h>
#include <stdint.h>

#define PUT(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define GET(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)

/* from the main thread: what to play, in a ring, and numbers in thousandths */
#define RING 16u
static struct { int what, strength; } ring[RING];
static unsigned asked, taken;
static int rolling, quiet;

void sounds_play(int what, float strength)
{
    unsigned at = asked;
    if (at - GET(&taken) >= RING) return;                   /* nobody listens, or too much at once */
    ring[at % RING].what = what;
    ring[at % RING].strength = (int)(strength * 1000);
    PUT(&asked, at + 1);
}
void sounds_roll(float speed) { PUT(&rolling, (int)(speed * 1000)); }
void sounds_on(int on) { PUT(&quiet, !on); }

/* ------------------------------------------------------------------ the audio thread's */

typedef struct { float wait, phase, pitch, bend, loud, fade; } tone;    /* seconds, cycles, Hz, per second */
#define TONES 48
static tone tones[TONES];
static int next_tone;
static uint32_t seed = 1;
static float speed, low, lower, volume;

static float noise(void)                                    /* -1..1 */
{
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return (float)(int32_t)seed / 2147483648.0f;
}

/* bend: how fast the pitch falls; fade: how fast the sound does, both as the exponent for a second */
static void sound(float wait, float pitch, float bend, float loud, float fade)
{
    tones[next_tone] = (tone){ wait, 0, pitch, bend, loud, fade };
    next_tone = (next_tone + 1) % TONES;
}

static void knock(float wait, float strength, float deep)
{
    float p = deep * (1 + 0.06f * noise());
    sound(wait, 410 * p, 2, 0.30f * strength, 38);
    sound(wait, 1130 * p, 2, 0.20f * strength * strength, 70);
    sound(wait, 2470 * p, 2, 0.14f * strength * strength, 130);
}

static void begin(int what, float strength)
{
    if (what == KNOCK) knock(0, strength, 1);
    else if (what == DROP) {
        sound(0, 560, 3.2f, 0.16f, 5);
        knock(0.10f, 0.6f, 0.8f);
        knock(0.21f, 0.5f, 0.7f);
        knock(0.42f, 1, 0.4f);
        sound(0.42f, 95, 1, 0.45f, 14);
    } else {
        static const float notes[5] = { 523.25f, 659.26f, 783.99f, 1046.5f, 1318.5f };
        for (int i = 0; i < 5; i++) {
            float t = 0.09f * (float)i;
            sound(t, notes[i], 0, 0.15f, 3.5f);
            sound(t, notes[i] * 2.76f, 0, 0.045f, 8);
            sound(t, notes[i] * 5.4f, 0, 0.02f, 18);
        }
    }
}

void sounds_fill(void *user, float *out, int frames, int channels, int rate)
{
    (void)user;
    const float dt = 1 / (float)rate;
    while (taken != GET(&asked)) {
        int what = ring[taken % RING].what;
        float strength = (float)ring[taken % RING].strength / 1000;
        PUT(&taken, taken + 1);
        begin(what, strength);
    }
    float to = (float)GET(&rolling) / 1000, full = GET(&quiet) ? 0 : 1;
    if (to > 12) to = 12;
    /* each tone is faded and bent once for all of these frames' steps, by the same factor */
    float fade[TONES], bend[TONES];
    for (int k = 0; k < TONES; k++) {
        fade[k] = expf(-tones[k].fade * dt);
        bend[k] = expf(-tones[k].bend * dt);
    }
    for (int i = 0; i < frames; i++) {
        speed += (to - speed) * 12 * dt;
        volume += (full - volume) * 60 * dt;
        float open = (250 + 170 * speed) * 6.28f * dt;      /* a low-pass filter, twice */
        if (open > 0.8f) open = 0.8f;
        low += (noise() - low) * open;
        lower += (low - lower) * open;
        float s = lower * 0.055f * speed;
        for (int k = 0; k < TONES; k++) {
            tone *t = &tones[k];
            if (t->loud < 1e-5f) continue;
            if (t->wait > 0) { t->wait -= dt; continue; }
            s += t->loud * sinf(6.2831853f * t->phase);
            t->phase += t->pitch * dt;
            if (t->phase >= 1) t->phase -= 1;
            t->pitch *= bend[k];
            t->loud *= fade[k];
        }
        s = tanhf(s * volume);                              /* many at once get no louder than full */
        for (int c = 0; c < channels; c++) *out++ = s;
    }
}
