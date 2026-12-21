/* What runtime/font.c, cff.c and emoji.c share: a font file read with every offset checked,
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
    int family, style;                /* what was asked for, for characters it lacks: 0 sans, 1 serif, 2 mono; 1 bold, 2 italic */
    uint64_t key;                     /* a font opened for those: which it is */
    struct {                          /* CFF outlines in place of glyf: places in the file, 0 for none */
        uint32_t at, n;               /* the table; n 0: glyf */
        int two;                      /* it is CFF2 */
        uint64_t chars, subrs, fonts, select, vary, top, top_end;
    } cff;
    uint32_t gsub, colr, cpal, sbix, cblc, cbdt, cbdt_n;  /* an emoji font's, 0 if it has none */
    glyph *cache;                     /* that many slots, id 0xffff empty */
    int slots, cached;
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
void capk__font_line(outline *o, float x0, float y0, float x1, float y1);     /* a line of it, in pixels */
/* the whole pixels that o covers, as edges; 0 if there are none, or it is absurdly far out */
int  capk__font_bounds(const outline *o, float limit, int *x0, int *y0, int *x1, int *y1);
/* how much of each pixel o covers, 0..255, in the w x h pixels from x, y: free it */
uint8_t *capk__font_fill(const outline *o, int x, int y, int w, int h);

/* cff.c. The table at at, n bytes long, is f's CFF (two: CFF2): 0 if it cannot be read */
int  capk__cff_open(capk_font *f, uint32_t at, uint32_t n, int two);
void capk__cff_outline(const capk_font *f, int g, const xform *m, outline *o);

/* emoji.c. A character of n bytes at s, as capk_char_next has it: is it a color emoji, in text in
   f (NULL: the 5x7 font)? How far it moves the pen, in 1/64 pixel, or -1 if it is not one. Any
   thread may ask; one with c, to draw it with the pen at x, base, only the main thread. */
int  capk__emoji(capk_canvas *c, const capk_font *f, int x, int base, int px, uint32_t color,
                 const char *s, size_t n);
unsigned capk__together(unsigned a, unsigned b);      /* a and the b after it as one letter: Korean, and Japanese voice marks. 0: they are not */
int  capk__unseen(unsigned cp);       /* 1 for joiners, variation selectors and the like */
#endif
