/* A terminal without a screen or a shell (vt.c): bytes from a program go in with vt_put, and a grid of
 * cells comes out. It does what xterm does, as far as today's programs ask for it (TERM=xterm-256color). */
#ifndef VT_H
#define VT_H
#include <stddef.h>
#include <stdint.h>

/* a cell: its character, 0 for one that was never written, with how it looks in the bits above it */
typedef struct { uint32_t ch, fg, bg; } vt_cell;
#define VT_CHAR 0x1fffff
enum {
    VT_BOLD = 1 << 21, VT_DIM = 1 << 22, VT_ITALIC = 1 << 23, VT_UNDER = 1 << 24, VT_INVERSE = 1 << 25,
    VT_HIDDEN = 1 << 26, VT_STRIKE = 1 << 27,
    VT_WIDE = 1 << 28, VT_TAIL = 1 << 29        /* the two halves of a character that is 2 cells wide */
};
/* a color: 0 the default, VT_INDEX | 0..255 of the palette, or VT_RGB | 0xRRGGBB */
#define VT_INDEX 0x01000000u
#define VT_RGB   0x02000000u

#define VT_HISTORY 3000                         /* lines kept above the screen */
#define VT_MAX_COLS 500
#define VT_MAX_ROWS 300

/* rows in a ring: the screen's first is at first, and hist more lie before it. wrap: the row goes on in
   the next one, as a line too long for one row */
typedef struct { vt_cell *cells; uint8_t *wrap; int cap, first, hist; } vt_page;
typedef struct { int x, y, late, origin, set, line[2]; vt_cell pen; } vt_cursor;
typedef struct vt {
    int cols, rows;
    vt_page page[2];                            /* 1: the alternate screen, for editors and the like, without history */
    int alt;
    int64_t total;                              /* rows that ever went up off the screen: the first row's number */
    vt_cursor cur, saved[2];                    /* late: the row is full, and the next character starts a new one */
    int top, bottom;                            /* the region that scrolls, both ends in it */
    uint8_t tab[VT_MAX_COLS];

    /* modes that a program sets */
    int hidden, shape, reverse;                 /* the cursor: hidden, its shape as in DECSCUSR (0..6); the screen inverse */
    int wraps, insert, newline;
    int app_cursor, brackets, focus;            /* what keys, pastes and the focus send */
    int mouse, sgr;                             /* 0, 1000, 1002 or 1003: what of the mouse to send; and how */
    char title[128];
    unsigned bells, changes;                    /* counted up */
    uint32_t ink, paper;                        /* 0xRRGGBB, set by the app: the default colors, for a program that asks */

    void (*send)(void *user, const char *s, size_t n);  /* an answer to the program */
    void *user;

    /* the parser's own */
    int state, need, np, inter, lead;
    unsigned cp, least, last;
    int p[24];
    uint32_t sub;                               /* which of p came after a ':' */
    char str[160];
    int nstr;
} vt;

int  vt_open(vt *t, int cols, int rows);        /* t is all 0, or has send and user set. 0, or -1: no memory */
void vt_free(vt *t);
void vt_reset(vt *t);                           /* as new, but for the history */
int  vt_resize(vt *t, int cols, int rows);      /* lines are wrapped anew; row numbers change. -1: as it was */
void vt_put(vt *t, const void *bytes, size_t n);

/* the row y of the screen, or of the history: -1 is the last one there, -t->page[t->alt].hist the oldest */
vt_cell *vt_row(const vt *t, int y);
int      vt_wraps(const vt *t, int y);          /* it goes on in the next row */
int      vt_length(const vt *t, int y);         /* without the empty cells at its end */
int      vt_width(unsigned cp);                 /* 0, 1 or 2 cells */
/* what is written from x0, y0 up to but not with x1, y1: malloc'd UTF-8; a line that wraps is one line */
char    *vt_text(const vt *t, int x0, int y0, int x1, int y1);
/* the word at *x0, *y0, over the ends of rows, up to but not with *x1, *y1; the cell alone if there is none */
void     vt_word(const vt *t, int *x0, int *y0, int *x1, int *y1);

/* what the keys send, into s; returns how many bytes */
enum { VT_SHIFT = 1, VT_ALT = 2, VT_CTRL = 4 };
enum { VT_UP = 1, VT_DOWN, VT_RIGHT, VT_LEFT, VT_HOME, VT_END, VT_INS, VT_DEL, VT_PGUP, VT_PGDN,
       VT_ESC, VT_TABKEY, VT_ENTER, VT_BACK, VT_F1, VT_F12 = VT_F1 + 11 };
#define VT_KEY 32                               /* the size of s */
int   vt_key(const vt *t, int key, int mods, char *s);
int   vt_char(unsigned cp, int mods, char *s);  /* a character, typed with ctrl or alt held */
/* a mouse's button (0 left, 1 middle, 2 right, 64 and 65 the wheel) at a cell; down 1, up 0, or 2 for a move */
int   vt_mouse(const vt *t, int button, int down, int x, int y, char *s);
/* text to paste, as the program wants it, without what a paste could do harm with: malloc'd, *n bytes */
char *vt_paste(const vt *t, const char *text, size_t *n);
#endif
