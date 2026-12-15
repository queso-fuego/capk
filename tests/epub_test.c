/* read's EPUB side on the host, under ASan and UBSan: books made here (books.h) opened, read,
 * laid out and searched, then cut short and with bytes changed, which must neither crash nor
 * hang. The fonts are the host's, found by the Makefile; without any, the layout is not tested.
 *   epub_test DIR FONT...                the test, writing its books to DIR
 *   epub_test -r FONT... -- BOOK...      reads each BOOK: a line for what fails, and the totals
 *   epub_test -p OUT.png FONT... -- BOOK CHAPTER PAGE   draws a page */
#define BOOKS_DEFLATE
#include "books.h"
#include "../apps/read/layout.h"
#include "../tools/png.h"
#include <android/font_matcher.h>
#include <time.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL epub: "); \
    printf(__VA_ARGS__); printf("  (%s:%d)\n", __FILE__, __LINE__); } } while (0)

int __android_log_print(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
    return 0;
}
/* font.c's system fonts are not used here */
AFontMatcher *AFontMatcher_create(void) { return NULL; }
void AFontMatcher_destroy(AFontMatcher *m) { (void)m; }
void AFontMatcher_setStyle(AFontMatcher *m, uint16_t w, bool i) { (void)m; (void)w; (void)i; }
AFont *AFontMatcher_match(const AFontMatcher *m, const char *family, const uint16_t *text,
                          const uint32_t n, uint32_t *run)
{
    (void)m; (void)family; (void)text; (void)n; (void)run;
    return NULL;
}
uint16_t AFont_getWeight(const AFont *f) { (void)f; return 400; }
bool AFont_isItalic(const AFont *f) { (void)f; return 0; }
size_t AFont_getAxisCount(const AFont *f) { (void)f; return 0; }
const char *AFont_getFontFilePath(const AFont *f) { (void)f; return NULL; }
size_t AFont_getCollectionIndex(const AFont *f) { (void)f; return 0; }
void AFont_close(AFont *f) { (void)f; }

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static fonts the_fonts;
static look the_look = { &the_fonts, 900, 1500, 42, 420 };

static void write_file(const char *path, const void *d, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(d, 1, n, f) != n || fclose(f)) { perror(path); exit(1); }
}

static int para_with(const doc *d, const char *text)           /* the paragraph that has text, or -1 */
{
    const char *s = strstr(d->text, text);
    for (int i = 0; s && i < d->np; i++)
        if (s - d->text >= d->p[i].from && s - d->text < d->p[i].to) return i;
    return -1;
}
static int style_of(const doc *d, const char *text)
{
    const char *s = strstr(d->text, text);
    int style = -1;
    for (int i = 0; s && i < d->nr && d->r[i].at <= s - d->text; i++) style = d->r[i].style;
    return style;
}

/* what must hold for any document, however damaged */
static void sound(const doc *d)
{
    int at = 0;
    for (int i = 0; i < d->np; i++) {
        CHECK(d->p[i].from == at && d->p[i].to >= at && d->p[i].to < d->len, "paragraph %d of %d is at %d to %d, not %d",
              i, d->np, d->p[i].from, d->p[i].to, at);
        at = d->p[i].to + 1;
    }
    CHECK(at == d->len && (int)strlen(d->text) <= d->len, "%d bytes in paragraphs, of %d", at, d->len);
    for (int i = 0; i < d->nr; i++)
        CHECK(d->r[i].link < d->nlinks && (i ? d->r[i].at > d->r[i - 1].at : d->r[i].at == 0), "run %d is at %d", i, d->r[i].at);
}
static void sound_pages(const laid *t)
{
    int at = 0;
    CHECK(t->npg >= 1, "no pages");
    for (int i = 0; i < t->npg; i++) {
        const leaf *p = &t->pg[i];
        CHECK(p->line == at && (p->n > 0 || !t->nln), "page %d starts at line %d, not %d", i, p->line, at);
        at += p->n;
        for (int k = p->line; k < p->line + p->n; k++) {
            const line *q = &t->ln[k];
            CHECK(k == p->line || q->y + q->h <= t->l.h, "page %d: line %d ends at %d of %d", i, k, q->y + q->h, t->l.h);
            for (int j = q->piece; j < q->piece + q->n; j++) {
                const piece *c = &t->pc[j];
                CHECK(c->from >= 0 && c->to >= c->from && c->to <= t->d->len && c->x >= 0, "piece %d: %d to %d at %d", j,
                      c->from, c->to, c->x);
            }
        }
        CHECK(laid_page(t, p->from) == i || (i && t->pg[i - 1].from == p->from), "byte %d is not on page %d", p->from, i);
    }
    CHECK(at == t->nln, "%d lines in pages, of %d", at, t->nln);
}

static void check_chapter(const epub *b)
{
    doc *d = epub_chapter(b, 0);
    CHECK(d, "chapter 1 does not read");
    if (!d) return;
    sound(d);
    CHECK(strstr(d->text, "It was a bright cold day, and the clocks were striking thirteen, or so they said."),
          "spaces or styles break the text");
    CHECK(strstr(d->text, "Caf\xc3\xa9, na\xc3\xafve \xe2\x80\x94 \xe2\x80\x9cquoted\xe2\x80\x9d \xe2\x80\xa6 2 < 3."),
          "entities are wrong");
    CHECK(!strstr(d->text, "not shown") && !strstr(d->text, "hidden words"), "hidden text shows");
    CHECK(d->np && d->p[0].heading == 1 && d->p[0].align == CENTER, "the heading is not one, or not centered");
    CHECK(style_of(d, "clocks") == BOLD && style_of(d, "thirteen") == BOLD && style_of(d, "so they") == ITALIC &&
          style_of(d, "It was") == 0 && style_of(d, "code in") == MONO && style_of(d, "in it,") == 0,
          "bold, italic or code is wrong");
    int p = para_with(d, "in the middle"), r = para_with(d, "at the right");
    CHECK(p >= 0 && d->p[p].align == CENTER && r >= 0 && d->p[r].align == RIGHT, "align is wrong");
    p = para_with(d, "first bullet");
    CHECK(p >= 0 && d->p[p].marker == 4 && d->p[p].depth == 1 && para_with(d, "9. nine") >= 0 &&
          para_with(d, "10. ten") >= 0, "the lists are wrong");
    p = para_with(d, "A quote");
    CHECK(p > 0 && d->p[p].depth == 1 && d->p[p - 1].rule, "the rule or the quote is wrong");
    p = para_with(d, "int main");
    CHECK(p >= 0 && d->p[p].pre && d->p[p + 1].tight && para_with(d, "    return 0;") == p + 2, "<pre> is wrong");
    p = para_with(d, "After a break");
    CHECK(p > 0 && d->p[p].tight && para_with(d, "A web link.") == p - 1, "<br> is wrong");
    CHECK(d->npics == 1 && !strcmp(d->pic[0].src, "../images/stripes.png") && !memcmp(d->text + d->pic[0].at, OBJECT, 3),
          "the picture is wrong");
    CHECK(d->nlinks == 2, "%d links, not 2", d->nlinks);
    char *id = NULL;
    int c = d->nlinks ? epub_link(b, 0, d->link[0], &id) : -1;
    CHECK(c == 2 && id && !strcmp(id, "n1"), "the note's link goes to chapter %d, %s", c, id ? id : "-");
    doc *notes = epub_chapter(b, 2);
    int at = notes && id ? doc_anchor(notes, id) : -1;
    CHECK(at > 0 && !strncmp(notes->text + at, "1. A note", 9), "the note is not at %d", at);
    free(id);
    CHECK(epub_link(b, 0, "https://example.org/", &id) < 0 && !id, "a web link leads into the book");
    doc_free(notes);
    size_t n;
    int w, h;
    char *pic = epub_picture(b, 0, d->pic[0].src, 0, &n);
    CHECK(pic && picture_size(pic, n, &w, &h) && w == 160 && h == 96, "the picture does not read");
    free(pic);
    doc_free(d);
}

static void check_find(const epub *b)
{
    doc *d = epub_chapter(b, 1);
    int len, at = d ? doc_find(d, "XYLOPHONE", 0, &len) : -1;
    CHECK(at > 0 && len == 9 && !strncmp(d->text + at, "Xylophone", 9), "a search finds nothing");
    CHECK(d && doc_find(d, "xylophone", at + 1, &len) < 0, "or finds it twice");
    CHECK(d && doc_find(d, "", 0, &len) < 0, "an empty search finds something");
    doc_free(d);
    d = epub_chapter(b, 0);
    at = d ? doc_find(d, "CAF\xc3\x89, na\xc3\xafve", 0, &len) : -1;
    CHECK(at > 0 && len == 13, "a search does not see past accents' case");
    at = d ? doc_find(d, "\"quoted\"", 0, &len) : -1;
    CHECK(at > 0 && len == 12, "a search does not see past curly quotes");
    doc_free(d);
}

static void check_layout(const epub *b)
{
    for (int px = 20; px <= 120; px += 25)
        for (int i = 0; i < b->nch; i++) {
            look l = the_look;
            l.px = px;
            laid *t = lay_out(b, i, &l);
            CHECK(t, "chapter %d does not lay out at %d px", i, px);
            if (t) sound_pages(t);
            for (int k = 0; t && k < t->nln; k++) {     /* nothing sticks out, unless one letter would */
                const line *q = &t->ln[k];
                for (int j = q->piece; j < q->piece + q->n; j++) {
                    char s[2048];
                    const piece *p = &t->pc[j];
                    snprintf(s, sizeof s, "%.*s", p->to - p->from, t->d->text + p->from);
                    int w = p->pic >= 0 ? p->pic_w
                          : capk_font_width(p->style & MONO ? the_fonts.mono : the_fonts.text[p->style & 3], p->px, s);
                    CHECK(p->x + w <= l.w + 2, "at %d px, chapter %d line %d is %d wide of %d: %s", px, i, k, p->x + w, l.w, s);
                }
            }
            laid_free(t);
        }
    /* a place holds when the text size changes */
    laid *t = lay_out(b, 1, &the_look);
    int len, at = t ? doc_find(t->d, "xylophone", 0, &len) : -1;
    int pg = t ? laid_page(t, at) : 0;
    CHECK(t && pg > 5 && t->pg[pg].from <= at && (pg + 1 == t->npg || t->pg[pg + 1].from > at), "the word is not on page %d", pg);
    laid_free(t);
}

/* a book from bytes that may be damaged, read all through */
static void try_book(const char *path, const void *d, size_t n, int *opened)
{
    char err[100];
    write_file(path, d, n);
    epub *b = epub_open(path, err, sizeof err);
    if (!b) return;
    ++*opened;
    for (int i = 0; i < b->nch; i++) {
        laid *t = lay_out(b, i, &the_look);
        if (t) { sound(t->d); sound_pages(t); }
        laid_free(t);
    }
    epub_close(b);
}

static void check_damage(const char *path)
{
    bytes e = make_epub(1);
    int opened = 0, tried = 0;
    for (size_t n = 0; n < e.n; n += e.n / 150 + 1, tried++) try_book(path, e.d, n, &opened);
    srand(7);
    for (int i = 0; i < 600; i++, tried++) {
        bytes c = { 0 };
        add(&c, e.d, e.n);
        for (int k = 1 + rand() % 6; k; k--) c.d[(size_t)rand() % c.n] = (uint8_t)rand();
        /* and in the directory, where the sizes and offsets are */
        if (i % 2) c.d[c.n - 1 - (size_t)rand() % 900] = (uint8_t)rand();
        try_book(path, c.d, c.n, &opened);
        free(c.d);
    }
    free(e.d);
    /* the parser alone, past the checksums: a chapter with pieces moved, cut and doubled */
    static const char *const bits[] = { "<p>", "</p>", "<div", ">", "<b>", "</i>", "<ul><li>", "</ul>", "&amp;", "&#x", "&",
        "<![CDATA[", "]]>", "<!--", "-->", "text ", "\n", "<pre>", "</pre>", "<img src='a'/>", "<a href=\"x#y\">", "</a>",
        "<br/>", "<hr/>", "<style>p.x{font-weight:bold}/*", "</style>", "<script>", "\"", "'", "<ol start='99999'><li>",
        " class='x y'", "\xc2\xad", "\xe2\x80", "\xff", "<h1 style='text-align:center;display'>", "<table><tr><td>", OBJECT, "<" };
    for (int i = 0; i < 20000; i++) {
        bytes c = { 0 };
        for (int k = rand() % 60; k; k--) adds(&c, bits[(size_t)rand() % (sizeof bits / sizeof *bits)]);
        add(&c, "", 1);
        doc *d = html_parse((char *)c.d, c.n - 1, NULL, NULL);
        CHECK(d, "the parser gives up on: %s", (char *)c.d);
        if (d) sound(d);
        doc_free(d);
        free(c.d);
    }
    bytes deep = { 0 };
    for (int i = 0; i < 100000; i++) adds(&deep, "<div><b>");
    adds(&deep, "deep");
    add(&deep, "", 1);
    doc *d = html_parse((char *)deep.d, deep.n - 1, NULL, NULL);
    CHECK(d && !strcmp(d->text, "deep\n"), "100000 open elements lose the text");
    doc_free(d);
    free(deep.d);
    if (!fails) printf("ok   epub: text, styles, contents, links, search, layout; %d of %d damaged books opened; %d checks\n",
                       opened, tried, checks);
}

static int read_books(int n, char **path)
{
    int ok = 0, chapters = 0, bad = 0, pages = 0, toc = 0, pics = 0, lost = 0;
    double slowest = 0, longest = 0;
    for (int i = 0; i < n; i++) {
        char err[100];
        double t0 = now();
        epub *b = epub_open(path[i], err, sizeof err);
        double t1 = now();
        if (t1 - t0 > longest) longest = t1 - t0;
        if (!b) { printf("book %d: %s\n", i + 1, err); continue; }
        ok++;
        toc += b->ntoc > 0;
        size_t text = 0;
        for (int c = 0; c < b->nch; c++) {
            t0 = now();
            laid *t = lay_out(b, c, &the_look);
            t1 = now();
            if (t1 - t0 > slowest) slowest = t1 - t0;
            chapters++;
            if (!t) { bad++; printf("book %d: chapter %d of %d does not read\n", i + 1, c + 1, b->nch); continue; }
            sound(t->d);
            sound_pages(t);
            pages += t->npg;
            text += (size_t)t->d->len;
            for (int k = 0; k < t->d->npics; k++) {
                size_t size;
                int w, h;
                char *p = epub_picture(b, c, t->d->pic[k].src, 256 << 10, &size);
                pics++;
                if (!p || !picture_size(p, size, &w, &h)) lost++;
                free(p);
            }
            laid_free(t);
        }
        if (text < 2000) printf("book %d: only %d bytes of text in %d chapters\n", i + 1, (int)text, b->nch);
        if (!b->ntoc) printf("book %d: no contents\n", i + 1);
        epub_close(b);
    }
    printf("%d of %d books read, %d with contents; %d chapters, %d bad; %d pages; %d pictures, %d without a size; "
           "slowest open %.0f ms, chapter %.0f ms\n", ok, n, toc, chapters, bad, pages, pics, lost,
           longest * 1e3, slowest * 1e3);
    return fails != 0;
}

int main(int argc, char **argv)
{
    int mode = argc > 1 && argv[1][0] == '-' ? argv[1][1] : 0, at = mode == 'r' ? 2 : mode == 'p' ? 3 : 2, n = 0;
    for (; at < argc && strcmp(argv[at], "--"); at++, n++) {
        capk_font *f = capk_font_file(argv[at], 0);
        if (!f) { printf("epub: %s is no font\n", argv[at]); return 1; }
        if (n < 4) the_fonts.text[n] = f; else the_fonts.mono = f;
    }
    if (mode == 'r') return read_books(argc - at - 1, argv + at + 1);
    if (mode == 'p' && at + 3 < argc) {
        char err[100];
        epub *b = epub_open(argv[at + 1], err, sizeof err);
        laid *t = b ? lay_out(b, atoi(argv[at + 2]), &the_look) : NULL;
        if (!t) { printf("no page: %s\n", err); return 1; }
        int w = the_look.w + 120, h = the_look.h + 120;
        capk_canvas c = { calloc((size_t)w * (size_t)h, 4), w, h, w };
        inks k = { RGB(34, 30, 24), RGB(140, 130, 110), RGB(30, 100, 160), RGB(250, 220, 120) };
        capk_clear(&c, RGB(255, 253, 246));
        laid_draw(&c, t, atoi(argv[at + 3]), 60, 60, &k, 0, 0, NULL, NULL);
        printf("page %s of %d\n", argv[at + 3], t->npg);
        return png_write(argv[2], c.px, w, h, w, 0);
    }
    char path[512];
    for (int epub3 = 0; epub3 < 2; epub3++) {
        bytes e = make_epub(epub3);
        char err[100];
        snprintf(path, sizeof path, "%s/sample%d.epub", argv[1], epub3 + 2);
        write_file(path, e.d, e.n);
        free(e.d);
        epub *b = epub_open(path, err, sizeof err);
        CHECK(b, "the sample does not open: %s", err);
        if (!b) return 1;
        CHECK(!strcmp(b->title, "The capk Reader & Co.") && !strcmp(b->author, "A. Tester"), "it is %s by %s", b->title, b->author);
        CHECK(b->nch == 3 && b->ntoc == 4, "%d chapters and %d contents, not 3 and 4", b->nch, b->ntoc);
        if (b->nch != 3 || b->ntoc != 4) return 1;
        CHECK(!strcmp(b->toc[0].title, "One: The beginning") && b->toc[0].chapter == 0 && !b->toc[0].id &&
              b->toc[2].chapter == 1 && b->toc[2].level == 1 && b->toc[2].id && !strcmp(b->toc[2].id, "part") &&
              b->toc[3].chapter == 2 && b->toc[3].level == 0, "the contents are wrong");
        check_chapter(b);
        check_find(b);
        if (n) check_layout(b);
        epub_close(b);
    }
    bytes pdf = make_pdf(8);
    snprintf(path, sizeof path, "%s/sample.pdf", argv[1]);
    write_file(path, pdf.d, pdf.n);
    free(pdf.d);
    snprintf(path, sizeof path, "%s/damaged.epub", argv[1]);
    check_damage(path);
    return fails != 0;
}
