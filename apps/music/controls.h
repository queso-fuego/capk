/* What a player shows, for the video app too. */
#ifndef MUSIC_CONTROLS_H
#define MUSIC_CONTROLS_H
#include "capk.h"
const char *clock_text(char *d, size_t n, int64_t ms);          /* "1:05" or "1:00:05", in d */
void triangle(capk_canvas *c, int x, int y, int w, int h, int left, uint32_t color);    /* pointing right or left */
/* a triangle, or (on) two bars, around cx, cy in a circle of radius u */
void play_sign(capk_canvas *c, int cx, int cy, int u, int on, uint32_t color);
/* the line that a song or video is moved in: done of it, 0..1, in color, with a knob there, larger while held */
void seek_bar(capk_canvas *c, capk_app *a, capk_box track, float done, int held, uint32_t rest, uint32_t color);
float seek_at(capk_box track, float x);                         /* 0..1: where in it a finger at x is */
#endif
