/* png: write an RGB PNG (8 bits a channel, no alpha) from 0xXXBBGGRR pixels, the layout of a
 * capk_canvas. Compressed with LZ77 and deflate's fixed Huffman codes: good enough for drawn
 * images with flat colors. Returns 0, or -1 with errno set. */
#ifndef PNG_H
#define PNG_H
#include <stdint.h>

int png_write(const char *path, const uint32_t *px, int w, int h, int stride);

#endif
