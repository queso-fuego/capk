/* The characters that fill their cell, drawn here rather than by a font, so that they meet the ones beside
 * them (glyphs.c). */
#ifndef GLYPHS_H
#define GLYPHS_H
#include "capk.h"
int glyph_draws(unsigned cp);       /* 1: lines and corners, blocks and shades, and braille's dots */
void glyph_draw(capk_canvas *c, capk_box cell, unsigned cp, uint32_t ink, uint32_t paper);
#endif
