/* The sounds, each worked out from random numbers as it plays, so none is a recording that comes
 * round again. No Android in here, and no locks or memory: sounds_fill may run on the audio thread. */
#ifndef SOUNDS_H
#define SOUNDS_H
#include <stdint.h>

enum { WHITE, PINK, BROWN, RAIN, WAVES, STREAM, WIND, FAN, SOUNDS };

typedef struct { float b1, b2; } svf;                   /* a filter with a resonance; its state */
typedef struct { float re, im, turn, rise, fall, left, right; int blocks; } ping;   /* a drop or a bubble; blocks: for how long yet */
typedef struct { float t, secs, size, pan, env, low[2][2]; } swell;       /* of the sea */
#define PINGS 24
#define POLES 7

typedef struct {
    uint64_t seed;
    int rate;                           /* what follows is for this one; 0: nothing yet */
    float unit;                         /* from a random number to a sample */
    float gain[SOUNDS], master;         /* as they are now, on their way to what was asked for */
    float pole[POLES], zero[POLES];
    float pink_x[4][POLES], pink_y[4][POLES];
    float brown[2][3];
    float rain[2][3], rain_low[2], shower, shower_to;
    ping drop[PINGS], bubble[PINGS];
    float brook[2][2];
    swell wave[2];
    float surf[2][2];
    svf wind[2], whistle[2];
    float gust, gust_mid, gust_to, gust_for, wind_amp, whistle_amp;
    float fan[2][3], hum, blade, drift, drift_to;
} sounds;

/* the rest all 0 */
void sounds_seed(sounds *s, uint64_t seed);

/* frames * channels floats. level: how loud each sound is to be, 0..1 (0: off); master: all of them,
   0..1. Both are approached in steps too small to hear, also from one call to the next. However many
   sounds play, together they are no louder than one alone can be. */
void sounds_fill(sounds *s, const float level[SOUNDS], float master, float *out, int frames, int channels, int rate);
#endif
