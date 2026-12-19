#ifndef MUSIC_SPECTRUM_H
#define MUSIC_SPECTRUM_H
/* how loud each of n bands from 40 Hz to 16 kHz is, each as wide as the last in octaves: dBFS of
   the strongest sine in it, at least -120. x: SPECTRUM_IN samples at that rate. */
#define SPECTRUM_IN 4096
void spectrum(const float *x, int rate, float *db, int n);
#endif
