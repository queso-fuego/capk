/*
 * mkicon: render an app's launcher icon at build time. Linked with the app's icon.c (which
 * defines app_icon(), see capk.h) and runtime/gfx.c, built and run on the host.
 *
 *   mkicon SIZE out.png
 *
 * Draws at 4x SIZE and averages each 4x4 block, which smooths the edges gfx.c draws hard.
 * Prints the top-left pixel as #AARRGGBB: the adaptive icon's background color.
 */
#include "capk.h"
#include "png.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SS 4

int main(int argc, char **argv)
{
    int size = argc == 3 ? atoi(argv[1]) : 0;
    if (size < 16 || size > 2048) {
        fprintf(stderr, "usage: mkicon SIZE out.png\n");
        return 2;
    }
    int big = size * SS;
    capk_canvas c = { calloc((size_t)big * big, 4), big, big, big };
    uint32_t *out = malloc((size_t)size * size * 4);
    if (!c.px || !out) { fprintf(stderr, "mkicon: out of memory\n"); return 1; }
    capk_clear(&c, RGB(0, 0, 0));
    app_icon(&c);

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
    if (png_write(argv[2], out, size, size, size)) { perror(argv[2]); return 1; }
    printf("#ff%02x%02x%02x\n", out[0] & 0xff, out[0] >> 8 & 0xff, out[0] >> 16 & 0xff);
    free(c.px);
    free(out);
    return 0;
}
