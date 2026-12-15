/* The books: those found in shared storage, and what is remembered of each one read. */
#ifndef READ_LIBRARY_H
#define READ_LIBRARY_H
#include "capk.h"

#ifndef STORAGE                         /* tests/read_test.c has its own */
#define STORAGE "/storage/emulated/0"
#endif
#define PATH 1024

/* A place: in an EPUB the chapter and a byte of its text, which stays right when the text's size
   changes; in a PDF the page and how far down it, in 1/10000 of its height. */
typedef struct { int a, b; } place;
typedef struct { place at; char text[96]; } mark;
typedef struct {
    char *path, *title, *author;        /* never NULL */
    int64_t size, read;                 /* read: when it was last open (seconds), or 0 */
    int pdf, here;                      /* here: its file is there, as far as is known */
    place at;
    int permille;                       /* how far that is into the book */
    int single, invert;                 /* a PDF's: one page at a time, colors turned around */
    int zoom, across;                   /* and how it was zoomed, in percent, and 0 to 1000 of the width */
    mark *marks;                        /* in the book's order */
    int nmarks;
} book;

extern book **books;                    /* those read, the last one first, then the rest by title */
extern int nbooks;

/* How a book looks, the same for all EPUBs; saved with the library. */
typedef struct { int sans, size, margin, sepia; } settings;
extern settings look_of;

void  library_load(capk_app *a);
void  library_save(capk_app *a);        /* if something changed */
void  library_changed(void);            /* it is saved soon, and when the app pauses */
/* look for books on a thread; changed(app) is called when they are in. Finds only what the
   app may read: see capk_all_files. */
void  library_scan(capk_app *a, void (*changed)(capk_app *a));
int   library_scanning(void);
void  library_sort(void);
book *library_book(const char *path, int64_t size, int pdf);   /* the one with this path, or a new one */
void  library_name(book *b, const char *title, const char *author);    /* as the book itself has them */
void  library_forget(book *b);          /* its file was deleted */
void  library_mark(book *b, place at, const char *text);
void  library_unmark(book *b, int i);
int   place_before(place x, place y);   /* x comes before y */
int   is_book(const char *name);        /* by its name: 0, or 1 for an EPUB, 2 for a PDF */

#endif
