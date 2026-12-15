/* The EPUB side of read, with no Android in it, so that tests/epub_test.c runs it on the desktop:
 * zip.c reads the file, html.c turns a chapter into text with styles, epub.c knows the book,
 * and layout.c breaks a chapter into pages. A book is data from outside: every size and offset
 * in it is checked. What is opened here is only read afterwards, so any thread may use it. */
#ifndef READ_EPUB_H
#define READ_EPUB_H
#include <stddef.h>
#include <stdint.h>

/* ---- zip.c */
typedef struct {
    char *name;
    uint32_t crc, packed, size, at;     /* at: of its local header */
    int method, encrypted;
} zip_entry;
typedef struct { int fd, n; int64_t size; zip_entry *e; } zip;
zip  *zip_open(const char *path);       /* NULL: not a zip file */
void  zip_close(zip *z);
int   zip_find(const zip *z, const char *name);        /* its index, or -1; any case will do */
/* entry i unpacked, malloc'd with a 0 after it, and its size; NULL if it is damaged or bigger
   than max. With head set, its first max bytes will do. */
char *zip_read(const zip *z, int i, size_t max, int head, size_t *size);

/* ---- html.c */

/* Reading XML one tag or piece of text at a time, forgiving what is not well formed. Names
   are lower case and without their prefix: "dc:title" is "title". */
enum { XML_END, XML_TEXT, XML_OPEN, XML_CLOSE };
typedef struct {
    const char *s, *end;                /* what is still to read */
    int type, empty;                    /* empty: <name/>, which gets no XML_CLOSE */
    char name[24];
    const char *text;                   /* the text, still escaped, or the tag's attributes */
    int len, raw;                       /* raw: from CDATA, with nothing escaped */
} xml;
int   xml_next(xml *x);                 /* its type */
char *xml_attr(const xml *x, const char *name);        /* malloc'd, or NULL; name with its prefix */
/* text unescaped onto the end of out, spaces and all; returns how many bytes: at most len, and
   out needs that much room */
int   xml_text(const xml *x, char *out);
char *xml_utf8(char *d, size_t *size);  /* a file's text as UTF-8; takes d over */

enum { BOLD = 1, ITALIC = 2, MONO = 4, SMALL = 8, SUPER = 16, SUB = 32 };
enum { LEFT, CENTER, RIGHT };
#define OBJECT "\xef\xbf\xbc"           /* U+FFFC in the text: a picture */

typedef struct {
    int from, to;                       /* bytes of the text */
    uint8_t heading;                    /* 1 to 6, or 0 */
    uint8_t align, depth;               /* depth: how many lists and quotes it is in */
    uint8_t pre, indent;                /* indent: its first line */
    uint8_t marker;                     /* bytes at its start that are a list's bullet or number */
    uint8_t new_page, rule;             /* rule: <hr>, no text */
    uint8_t tight;                      /* after <br>, or a line of <pre>: goes on from the last */
} para;
typedef struct { int at, link; uint8_t style; } run;   /* from at to the next run's; link -1: none */
typedef struct { int at; char *src; } picture;
typedef struct { int at; char *id; } anchor;
typedef struct {
    char *text;                         /* the paragraphs, a newline after each */
    int len;
    para *p;      int np;
    run *r;       int nr;
    char **link;  int nlinks;           /* as the chapter has them */
    picture *pic; int npics;
    anchor *id;   int nids;
} doc;
/* room for one more after n in an array that grows by this alone: 1, or 0 without memory */
int  room(void **d, int n, size_t each);
/* the XHTML in s; css(user, href) gives a stylesheet, malloc'd, or NULL */
doc *html_parse(const char *s, size_t n, char *(*css)(void *user, const char *href), void *user);
void doc_free(doc *d);
int  doc_anchor(const doc *d, const char *id);          /* where it is, or -1 */

/* ---- epub.c */
typedef struct { char *path; int entry; int64_t before; } chapter;     /* before: bytes of those before it */
typedef struct { char *title, *id; int chapter, level; } contents;     /* id: an anchor, or NULL */
typedef struct {
    zip *z;
    char *title, *author;               /* never NULL */
    chapter *ch;  int nch;
    contents *toc; int ntoc;
    int64_t bytes;                      /* of all chapters: how far a place is into the book */
} epub;
epub *epub_open(const char *path, char *err, size_t n);        /* NULL, and err says why */
void  epub_close(epub *b);
doc  *epub_chapter(const epub *b, int i);                      /* NULL if it cannot be read */
/* a link in chapter i: the chapter it goes to and *id the anchor, malloc'd or NULL; -1 if it
   leads out of the book */
int   epub_link(const epub *b, int i, const char *href, char **id);
/* the picture src of chapter i, as zip_read gives it: all of it, or only its first head bytes if head
   is not 0 */
char *epub_picture(const epub *b, int i, const char *src, size_t head, size_t *size);
/* the size of a PNG, JPEG, GIF or WebP from its first bytes: 1, or 0 for anything else */
int   picture_size(const void *data, size_t n, int *w, int *h);
/* the next place at or after byte from where find is in d's text, any case, and *len, how many bytes
   of the text it takes; -1: none */
int   doc_find(const doc *d, const char *find, int from, int *len);

#endif
