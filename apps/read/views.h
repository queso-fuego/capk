/* The two kinds of book on the screen. Each view shows one book at a time and keeps where it is;
 * main.c has the fingers, the bars and the lists. changed() in both means: draw again, the
 * place or what is known of the book may be another. */
#ifndef READ_VIEWS_H
#define READ_VIEWS_H
#include "capk.h"
#include "layout.h"
#include "library.h"

typedef struct { uint32_t bg, bar, key, ink, dim, line, accent, on_accent, link, mark; } palette;

/* ---- pdfview.c */
int   pdfview_open(capk_app *a, int fd, place at, int single, int invert, void (*changed)(capk_app *a));
void  pdfview_close(void);
const char *pdfview_error(void);                /* why it did not open, or NULL */
int   pdfview_pages(void);                      /* 0 until it is open */
void  pdfview_mode(int single, int invert);
/* in the box v; dx: a single page dragged sideways, the next one coming in from the side */
void  pdfview_draw(capk_app *a, capk_canvas *c, capk_box v, const palette *p, float dx, int moving);
int   pdfview_turn(int by);                     /* to the next page (1) or the one before (-1), zoomed alike: 0 if none */
void  pdfview_grab(void);                       /* a finger came down: what it does starts from here */
/* by a finger's way, in pixels. past_x, past_y: what was left of it at the page's edges; but a
   scroll goes on to the next page, so there past_y is 0 */
void  pdfview_scroll(float dx, float dy, float *past_x, float *past_y);
void  pdfview_zoom(float by, float x, float y); /* around the screen's x, y */
float pdfview_zoomed(void);                     /* 1: the page fits */
int   pdfview_across(void);                     /* the view's middle on the page, 0 to 1000 of its width */
void  pdfview_set_zoom(int percent, int across);        /* as it was, after pdfview_open */
place pdfview_place(void);
void  pdfview_go(place at);
int   pdfview_find(const char *text);           /* NULL: no more; -1 if this Android cannot */
typedef struct { int page, n; float y; } pdf_hit;      /* a page with n boxes, the first y down it, 0..1 */
int   pdfview_hits(const pdf_hit **h, int *searching);

/* ---- epubview.c */
int   epubview_open(capk_app *a, const char *path, place at, char *err, size_t n, void (*changed)(capk_app *a));
void  epubview_close(void);
const epub *epubview_book(void);
void  epubview_look(const fonts *f, int px, int dpi, int w, int h);    /* lays out again if it is new */
void  epubview_draw(capk_app *a, capk_canvas *c, int x, int y, const inks *k, uint32_t dim, float dx, int step);
int   epubview_turn(int by);
place epubview_place(void);
int   epubview_permille(void);
int   epubview_page(int *pages);                /* in its chapter, from 0; -1 while it is laid out */
void  epubview_go(place at, int marked);        /* marked: bytes to mark there, as what a search found */
void  epubview_go_contents(int i);              /* an entry of the book's contents */
void  epubview_go_permille(int permille);
int   epubview_contents(void);                  /* the entry the place is in, or -1 */
/* follows the link at x, y of the page if there is one: 1, or 2 if it is the web's, in url */
int   epubview_tap(int x, int y, int slop, char *url, size_t n);
int   epubview_shows(place at);                 /* on the page shown */
void  epubview_text(char *s, size_t n);         /* how the page starts */
void  epubview_find(const char *text);          /* NULL: no more */
typedef struct { place at; int len; char text[120]; int from, to; } epub_hit;  /* from to: of text, what was found */
int   epubview_hits(const epub_hit **h, int *searching);

#endif
