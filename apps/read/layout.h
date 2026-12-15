/* A chapter broken into pages of lines, and drawing one of them. */
#ifndef READ_LAYOUT_H
#define READ_LAYOUT_H
#include "capk.h"
#include "epub.h"

typedef struct { capk_font *text[4], *mono; } fonts;    /* text[BOLD | ITALIC] */
typedef struct {
    const fonts *f;
    int w, h;                           /* of the page, in pixels */
    int px, dpi;                        /* the text's size, and the screen's density for pictures */
} look;

typedef struct {                        /* some of a line's text in one style, or a picture */
    int from, to, x, px, rise;          /* rise: above the baseline, for superscripts */
    int link, pic, pic_w, pic_h;        /* link and pic: -1 for none */
    uint8_t style;
} piece;
typedef struct {
    int from;                           /* the first byte of the text in it */
    int piece, n;
    int gap, h, base;                   /* space above it, its height, and the baseline in that */
    int y;                              /* in its page */
    uint8_t heading, first, new_page, rule;
} line;
typedef struct { int line, n, from; } leaf;                    /* a page */
typedef struct {
    doc *d;
    look l;
    int chapter;
    piece *pc; int npc;
    line *ln;  int nln;
    leaf *pg;  int npg;                 /* at least one */
} laid;

laid *lay_out(const epub *b, int chapter, const look *l);      /* on any thread; NULL if unreadable */
void  laid_free(laid *t);
int   laid_page(const laid *t, int at);        /* the page that has byte at of the text */

typedef struct { uint32_t ink, dim, link, mark; } inks;        /* mark: behind what a search found */
/* page i with its top left at x, y. Bytes from to to are marked (to 0: none). picture(user, src, w, h)
   gives a picture decoded for that size, or NULL if it is not there (yet). */
void  laid_draw(capk_canvas *c, const laid *t, int i, int x, int y, const inks *k, int from, int to,
                const capk_canvas *(*picture)(void *user, const char *src, int w, int h), void *user);
/* the link at x, y of page i, within slop pixels of its text: its index in d->link, or -1 */
int   laid_link(const laid *t, int i, int x, int y, int slop);

#endif
