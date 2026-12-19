#include "spectrum.h"
#include <math.h>

#define N SPECTRUM_IN
static float re[N], im[N], window[N], cs[N / 2], sn[N / 2];

static void fft(void)                               /* of re and im, in place: radix 2 */
{
    for (int i = 1, j = 0; i < N; i++) {            /* into bit-reversed order */
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= N; len *= 2)
        for (int i = 0; i < N; i += len)
            for (int k = 0; k < len / 2; k++) {
                int a = i + k, b = a + len / 2, w = k * (N / len);
                float x = re[b] * cs[w] + im[b] * sn[w], y = im[b] * cs[w] - re[b] * sn[w];
                re[b] = re[a] - x; im[b] = im[a] - y;
                re[a] += x; im[a] += y;
            }
}

void spectrum(const float *x, int rate, float *db, int n)
{
    static int ready;
    const float pi = 3.14159265f;
    for (int i = 0; i < N && !ready; i++) {
        window[i] = 0.5f - 0.5f * cosf(2 * pi * (float)i / N);
        if (i < N / 2) { cs[i] = cosf(2 * pi * (float)i / N); sn[i] = sinf(2 * pi * (float)i / N); }
    }
    ready = 1;
    for (int i = 0; i < N; i++) { re[i] = x[i] * window[i]; im[i] = 0; }
    fft();
    /* a full-scale sine is N / 4 here, with the window; power is kept in re */
    for (int i = 0; i <= N / 2; i++) re[i] = (re[i] * re[i] + im[i] * im[i]) * (4.0f / N) * (4.0f / N);
    float from = 40, top = rate / 2.0f < 16000 ? rate / 2.0f : 16000, grow = powf(top / from, 1.0f / (float)n);
    for (int b = 0; b < n; b++, from *= grow) {
        float lo = from * N / (float)rate, hi = lo * grow, most = 0;
        int i = (int)lo;
        if (hi - lo < 2) {                          /* narrower than the bins: between two of them */
            float at = (lo + hi) / 2, f;
            i = (int)at;
            f = at - (float)i;
            most = re[i] + (re[i + 1] - re[i]) * f;
        } else {
            for (; (float)i < hi && i < N / 2; i++) if (re[i] > most) most = re[i];
        }
        db[b] = most > 1e-12f ? 10 * log10f(most) : -120;
    }
}
