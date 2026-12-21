/* What runtime/font.c and runtime/emoji.c share: a font file read with every offset checked,
 * and outlines filled into masks. Not for apps, which have capk.h. */
#ifndef CAPK_FONT_H
#define CAPK_FONT_H
#include "capk.h"

typedef struct {
    uint16_t id, px;
    int16_t left, top;                /* the mask's top left, from the pen on the baseline */
    uint16_t w, h;
    uint8_t *mask;                    /* NULL for a glyph with nothing to draw */
} glyph;

struct capk_font {
    const uint8_t *d;
    size_t n;
    void *map;                        /* capk_font_file's mapping, to unmap */
    uint32_t glyf, glyf_n, loca, loca_n, hmtx, hmtx_n, cmap;
    int cmap_fmt;                     /* 4 or 12 */
    int upem, loca_long, nglyphs, nhm, ascender, descender, gap;
    int bold, slant;                  /* styles made from the outlines, for want of a file */
    uint32_t gsub, colr, cpal, sbix, cblc, cbdt, cbdt_n;  /* an emoji font's, 0 if it has none */
    glyph *cache;                     /* CACHE slots, id 0xffff empty */
    int cached;
    size_t bytes;                     /* in the cache's masks */
};

/* big-endian numbers in the file: 0 past its end */
static inline uint32_t u8(const capk_font *f, uint64_t at) { return at < f->n ? f->d[at] : 0; }
static inline uint32_t u16(const capk_font *f, uint64_t at)
{
    return at + 2 <= f->n ? (uint32_t)f->d[at] << 8 | f->d[at + 1] : 0;
}
static inline int s16(const capk_font *f, uint64_t at) { return (int16_t)u16(f, at); }
static inline uint32_t u32(const capk_font *f, uint64_t at) { return u16(f, at) << 16 | u16(f, at + 2); }
static inline float f2dot14(const capk_font *f, uint64_t at) { return (float)s16(f, at) / 16384; }

typedef struct { float x0, y0, x1, y1; } seg;
typedef struct {
    seg *s;                           /* free it */
    int n, cap, parts;                /* n -1: too many */
    float px_per_unit;
} outline;
typedef struct { float a, b, c, d, e, f; } xform;  /* x' = ax + cy + e, y' = bx + dy + f */

/* a font file, or NULL. color: one with color glyphs, which need not have outlines too */
capk_font *capk__font_file(const char *path, int index, int color);
int  capk__font_glyph(const capk_font *f, uint32_t cp);        /* 0: it has none for cp */
int  capk__font_units(const capk_font *f, int glyph);          /* its advance, in font units */
/* glyph g through m (in font units) added to o, in pixels, y down from the baseline */
void capk__font_outline(const capk_font *f, int g, const xform *m, outline *o);
/* the whole pixels that o covers, as edges; 0 if there are none, or it is absurdly far out */
int  capk__font_bounds(const outline *o, float limit, int *x0, int *y0, int *x1, int *y1);
/* how much of each pixel o covers, 0..255, in the w x h pixels from x, y: free it */
uint8_t *capk__font_fill(const outline *o, int x, int y, int w, int h);

/* emoji.c. A character of n bytes at s, as capk_char_next has it: is it a color emoji, in text in
   f (NULL: the 5x7 font)? How far it moves the pen, in 1/64 pixel, or -1 if it is not one. Any
   thread may ask; one with c, to draw it with the pen at x, base, only the main thread. */
int  capk__emoji(capk_canvas *c, const capk_font *f, int x, int base, int px, uint32_t color,
                 const char *s, size_t n);
int  capk__unseen(unsigned cp);       /* 1 for joiners, variation selectors and the like */
#endif
