#include "controls.h"
#include <stdio.h>

const char *clock_text(char *d, size_t n, int64_t ms)
{
    int s = (int)(ms / 1000);
    if (s < 3600) snprintf(d, n, "%d:%02d", s / 60, s % 60);
    else snprintf(d, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    return d;
}

void triangle(capk_canvas *c, int x, int y, int w, int h, int left, uint32_t color)
{
    for (int i = 0; i < h; i++) {
        int d = i < h / 2 ? i : h - 1 - i, n = (2 * d + 1) * w / h;
        capk_rect(c, left ? x + w - n : x, y + i, n, 1, color);
    }
}

void play_sign(capk_canvas *c, int cx, int cy, int u, int on, uint32_t color)
{
    int h = u * 7 / 10, w = h * 9 / 10;
    if (on) {
        capk_rect(c, cx - w / 2, cy - h / 2, w * 2 / 5, h, color);
        capk_rect(c, cx + w / 2 - w * 2 / 5, cy - h / 2, w * 2 / 5, h, color);
    } else {
        triangle(c, cx - w / 2 + w / 8, cy - h / 2, w, h, 0, color);
    }
}

void seek_bar(capk_canvas *c, capk_app *a, capk_box track, float done, int held, uint32_t rest, uint32_t color)
{
    int x = (int)(done * (float)track.w);
    capk_rect(c, track.x, track.y, track.w, track.h, rest);
    capk_rect(c, track.x, track.y, x, track.h, color);
    capk_circle(c, track.x + x, track.y + track.h / 2, capk_dp(a, held ? 11 : 8), color);
}

float seek_at(capk_box track, float x)
{
    float f = (x - (float)track.x) / (float)track.w;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}
