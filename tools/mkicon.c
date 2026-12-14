/*
 * mkicon: render an app's launcher icon at build time. Linked with the app's icon.c (which
 * defines app_icon(), see capk.h) and runtime/gfx.c, built and run on the host.
 *
 *   mkicon SIZE out.png [mono.png]
 *
 * Draws at 4x SIZE and averages each 4x4 block, which smooths the edges gfx.c draws hard.
 * Prints the top-left pixel as #AARRGGBB: the adaptive icon's background color.
 *
 * Built with -DICON_MONO, when icon.c also defines app_icon_mono(), it writes mono.png too:
 * white, with each pixel's brightness as its alpha, the layer Android 13+ tints for themed
 * icons.
 */
#include "capk.h"
#include "png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SS 4

/* Draws with fn at SS times size, then averages it down into out (size x size). */
static int render(void (*fn)(capk_canvas *), int size, uint32_t *out)
{
    int big = size * SS;
    capk_canvas c = { calloc((size_t)big * big, 4), big, big, big };
    if (!c.px) return -1;
    capk_clear(&c, RGB(0, 0, 0));
    fn(&c);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            uint32_t sum[3] = { 0, 0, 0 };
            for (int j = 0; j < SS; j++)
                for (int i = 0; i < SS; i++) {
                    uint32_t p = c.px[(size_t)(y * SS + j) * big + x * SS + i];
                    sum[0] += p & 0xff; sum[1] += p >> 8 & 0xff; sum[2] += p >> 16 & 0xff;
                }
            out[(size_t)y * size + x] = RGB((sum[0] + SS * SS / 2) / (SS * SS),
                                            (sum[1] + SS * SS / 2) / (SS * SS),
                                            (sum[2] + SS * SS / 2) / (SS * SS));
        }
    free(c.px);
    return 0;
}

int main(int argc, char **argv)
{
    int size = argc == 3 || argc == 4 ? atoi(argv[1]) : 0;
    if (size < 16 || size > 2048) {
        fprintf(stderr, "usage: mkicon SIZE out.png [mono.png]\n");
        return 2;
    }
#ifndef ICON_MONO
    if (argc == 4) { fprintf(stderr, "mkicon: icon.c has no app_icon_mono\n"); return 2; }
#endif
    uint32_t *out = malloc((size_t)size * size * 4);
    if (!out || render(app_icon, size, out)) { fprintf(stderr, "mkicon: out of memory\n"); return 1; }
    if (png_write(argv[2], out, size, size, size, 0)) { perror(argv[2]); return 1; }
    printf("#ff%02x%02x%02x\n", out[0] & 0xff, out[0] >> 8 & 0xff, out[0] >> 16 & 0xff);

#ifdef ICON_MONO
    if (argc == 4) {
        if (render(app_icon_mono, size, out)) { fprintf(stderr, "mkicon: out of memory\n"); return 1; }
        for (size_t i = 0; i < (size_t)size * size; i++) {
            uint32_t p = out[i];
            uint32_t luma = ((p & 0xff) * 299 + (p >> 8 & 0xff) * 587 + (p >> 16 & 0xff) * 114
                             + 500) / 1000;
            out[i] = luma << 24 | 0xffffff;
        }
        if (png_write(argv[3], out, size, size, size, 1)) { perror(argv[3]); return 1; }
    }
#endif
    free(out);
    return 0;
}
