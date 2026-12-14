/* png: write a PNG (8 bits a channel) from 0xAABBGGRR pixels, the layout of a capk_canvas:
 * RGB, or RGBA if alpha is set (otherwise the top byte is ignored). Compressed with LZ77 and deflate's fixed Huffman codes: good enough for drawn
 * images with flat colors. Returns 0, or -1 with errno set. */
#ifndef PNG_H
#define PNG_H
#include <stdint.h>

int png_write(const char *path, const uint32_t *px, int w, int h, int stride, int alpha);

#endif
