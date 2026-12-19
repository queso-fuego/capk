/* maze's sounds, worked out as they play. sounds_fill runs on the audio thread, the others on one
 * other thread. */
#ifndef SOUNDS_H
#define SOUNDS_H

enum { KNOCK, DROP, WIN };
void sounds_play(int what, float strength);     /* 0..1 */
void sounds_roll(float speed);                  /* the marble's, in cells a second; 0: it lies still */
void sounds_on(int on);
void sounds_fill(void *user, float *out, int frames, int channels, int rate);

#endif
