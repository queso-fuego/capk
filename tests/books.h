/* A small EPUB and a small PDF, made by the tests: no book goes in the repository. The EPUB has
 * what read knows: three chapters and a part of one, styles from CSS, lists, notes with links
 * both ways, a picture, a rule, preformatted text and odd characters. With BOOKS_DEFLATE defined
 * (and zlib linked) its files are packed, else stored. */
#ifndef BOOKS_H
#define BOOKS_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef BOOKS_DEFLATE
#include <zlib.h>
#endif

typedef struct { uint8_t *d; size_t n, cap; } bytes;
static void add(bytes *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) b->d = realloc(b->d, b->cap = 2 * (b->n + n) + 64);
    if (!b->d) abort();
    if (n) memcpy(b->d + b->n, d, n);
    b->n += n;
}
static void adds(bytes *b, const char *s) { add(b, s, strlen(s)); }
static void add16(bytes *b, unsigned v) { uint8_t d[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; add(b, d, 2); }
static void add32(bytes *b, uint32_t v) { add16(b, v & 0xffff); add16(b, v >> 16); }
static void add_be32(bytes *b, uint32_t v)
{
    uint8_t d[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    add(b, d, 4);
}

static uint32_t crc_of(const void *d, size_t n)
{
    uint32_t c = ~0u;
    for (const uint8_t *p = d; n--; p++) {
        c ^= *p;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
    }
    return ~c;
}

typedef struct { bytes file, dir; int n; } zipper;
static void zip_add(zipper *z, const char *name, const void *d, size_t n)
{
    const uint8_t *data = d;
    size_t packed = n;
    int method = 0;
#ifdef BOOKS_DEFLATE
    uint8_t *out = malloc(compressBound((uLong)n) + 64);
    z_stream s;
    memset(&s, 0, sizeof s);
    if (!out || deflateInit2(&s, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) abort();
    s.next_in = (Bytef *)(uintptr_t)d; s.avail_in = (uInt)n;
    s.next_out = out; s.avail_out = (uInt)compressBound((uLong)n) + 64;
    if (deflate(&s, Z_FINISH) != Z_STREAM_END) abort();
    if (s.total_out < n) { data = out; packed = s.total_out; method = 8; }
    deflateEnd(&s);
#endif
    uint32_t at = (uint32_t)z->file.n, crc = crc_of(d, n);
    for (int dir = 0; dir < 2; dir++) {
        bytes *b = dir ? &z->dir : &z->file;
        add32(b, dir ? 0x02014b50 : 0x04034b50);
        if (dir) add16(b, 20);
        add16(b, 20); add16(b, 0); add16(b, (unsigned)method);
        add32(b, 0x5a210000);                                   /* a date */
        add32(b, crc); add32(b, (uint32_t)packed); add32(b, (uint32_t)n);
        add16(b, (unsigned)strlen(name)); add16(b, 0);
        if (dir) { add16(b, 0); add16(b, 0); add16(b, 0); add32(b, 0); add32(b, at); }
        adds(b, name);
    }
    add(&z->file, data, packed);
    z->n++;
#ifdef BOOKS_DEFLATE
    free(out);
#endif
}
static void zip_text(zipper *z, const char *name, const char *s) { zip_add(z, name, s, strlen(s)); }
static bytes zip_done(zipper *z)
{
    uint32_t at = (uint32_t)z->file.n;
    add(&z->file, z->dir.d, z->dir.n);
    add32(&z->file, 0x06054b50); add32(&z->file, 0);
    add16(&z->file, (unsigned)z->n); add16(&z->file, (unsigned)z->n);
    add32(&z->file, (uint32_t)z->dir.n); add32(&z->file, at); add16(&z->file, 0);
    free(z->dir.d);
    return z->file;
}

/* a w x h PNG in stripes of two colors, its data stored, not packed */
static bytes make_png(int w, int h)
{
    bytes raw = { 0 }, z = { 0 }, p = { 0 };
    for (int y = 0; y < h; y++) {
        add(&raw, "", 1);
        for (int x = 0; x < w; x++) add(&raw, (x + y) / 16 % 2 ? "\x20\x90\xd0" : "\xf0\xc0\x30", 3);
    }
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw.n; i++) { a = (a + raw.d[i]) % 65521; b = (b + a) % 65521; }
    add(&z, "\x78\x01", 2);
    for (size_t i = 0; i < raw.n; i += 65535) {
        size_t k = raw.n - i < 65535 ? raw.n - i : 65535;
        add(&z, i + k == raw.n ? "\1" : "", 1);
        add16(&z, (unsigned)k); add16(&z, (unsigned)~k & 0xffff);
        add(&z, raw.d + i, k);
    }
    add_be32(&z, b << 16 | a);
    adds(&p, "\x89PNG\r\n\x1a\n");
    bytes head = { 0 };
    add_be32(&head, (uint32_t)w); add_be32(&head, (uint32_t)h); add(&head, "\x08\x02\0\0\0", 5);
    const struct { const char *tag; const bytes *d; } parts[] = { { "IHDR", &head }, { "IDAT", &z }, { "IEND", NULL } };
    for (int i = 0; i < 3; i++) {
        bytes c = { 0 };
        adds(&c, parts[i].tag);
        if (parts[i].d) add(&c, parts[i].d->d, parts[i].d->n);
        add_be32(&p, (uint32_t)c.n - 4);
        add(&p, c.d, c.n);
        add_be32(&p, crc_of(c.d, c.n));
        free(c.d);
    }
    free(head.d); free(raw.d); free(z.d);
    return p;
}

#define XHTML(head, body) "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<!DOCTYPE html>\n" \
    "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\"><head>" \
    "<title>not shown</title>" head "</head>\n<body>" body "</body></html>\n"

/* the book; epub3 0: its contents as NCX */
static bytes make_epub(int epub3)
{
    zipper z = { { 0 }, { 0 }, 0 };
    zip_text(&z, "mimetype", "application/epub+zip");
    zip_text(&z, "META-INF/container.xml", "<?xml version=\"1.0\"?><container version=\"1.0\" "
        "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles><rootfile "
        "full-path=\"OEBPS/book.opf\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>");
    bytes o = { 0 };
    adds(&o, "<?xml version=\"1.0\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:title>The capk  Reader &amp; Co.</dc:title>"
        "<dc:creator>A. Tester</dc:creator><dc:language>en</dc:language></metadata><manifest>"
        "<item id=\"c1\" href=\"text/one.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"c2\" href=\"text/chapter%20two.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"c3\" href=\"text/notes.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>"
        "<item id=\"pic\" href=\"images/stripes.png\" media-type=\"image/png\"/>");
    adds(&o, epub3 ? "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>"
                     "</manifest><spine>"
                   : "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>"
                     "</manifest><spine toc=\"ncx\">");
    adds(&o, "<itemref idref=\"c1\"/><itemref idref=\"c2\"/><itemref idref=\"c3\"/></spine></package>");
    zip_add(&z, "OEBPS/book.opf", o.d, o.n);
    free(o.d);
    if (epub3) zip_text(&z, "OEBPS/nav.xhtml", XHTML("",
        "<nav epub:type=\"toc\"><h1>Contents</h1><ol><li><a href=\"text/one.xhtml\">One: <i>The</i> beginning</a></li>"
        "<li><a href=\"text/chapter%20two.xhtml\">Two</a><ol><li><a href=\"text/chapter%20two.xhtml#part\">A part of "
        "two</a></li></ol></li><li><a href=\"text/notes.xhtml\">Notes</a></li></ol></nav>"
        "<nav epub:type=\"landmarks\"><ol><li><a href=\"text/one.xhtml\">Start</a></li></ol></nav>"));
    else zip_text(&z, "OEBPS/toc.ncx", "<?xml version=\"1.0\"?><ncx><docTitle><text>no</text></docTitle><navMap>"
        "<navPoint><navLabel><text>One: The beginning</text></navLabel><content src=\"text/one.xhtml\"/></navPoint>"
        "<navPoint><navLabel><text>Two</text></navLabel><content src=\"text/chapter%20two.xhtml\"/>"
        "<navPoint><navLabel><text>A part of two</text></navLabel><content src=\"text/chapter%20two.xhtml#part\"/>"
        "</navPoint></navPoint><navPoint><navLabel><text>Notes</text></navLabel><content src=\"text/notes.xhtml\"/>"
        "</navPoint></navMap></ncx>");
    zip_text(&z, "OEBPS/style.css", "@import url(other.css);\n/* p { font-weight: bold } */\n"
        "@media print { p { display: none } }\nh1, .mid { text-align: center }\n.strong { font-weight: bold }\n"
        "span.slant { font-style: italic }\n.gone { display: none }\np.in { text-indent: 1.5em; margin: 0 }\n"
        "div p.gone2 { display: none }\n");
#define LINK "<link rel=\"stylesheet\" type=\"text/css\" href=\"../style.css\"/>"
    bytes c = { 0 };
    adds(&c, XHTML(LINK "<style>.r { text-align: right }</style>",
        "<h1>One: The beginning</h1>\n<p>It was a  bright\n   cold day, and the <b>clocks</b> were striking "
        "<span class=\"strong\">thirteen</span>, or <span class=\"slant\">so they said</span>. Caf\xc3\xa9, "
        "na&iuml;ve &#8212; &ldquo;quoted&rdquo; &#x2026; 2 &lt; 3.<a epub:type=\"noteref\" id=\"back\" "
        "href=\"notes.xhtml#n1\"><sup>1</sup></a></p><p class=\"gone\">hidden words</p>"
        "<p class=\"mid\">in the middle</p><p class=\"r\">at the right</p>"
        "<ul><li>first bullet</li><li>second, with <code>code</code> in it, and long enough to wrap onto the "
        "next line of a narrow phone screen, where it lines up</li></ul>"
        "<ol start=\"9\"><li>nine</li><li><p>ten</p></li></ol><hr/>"
        "<blockquote><p>A quote is set in from the left.</p></blockquote>"
        "<p><img src=\"../images/stripes.png\" alt=\"stripes\"/></p>"
        "<pre>int main(void)\n{\n    return 0;\n}</pre><p>A web <a href=\"https://example.org/\">link</a>.<br/>"
        "After a break.</p>"));
    zip_add(&z, "OEBPS/text/one.xhtml", c.d, c.n);
    c.n = 0;
    adds(&c, "<?xml version=\"1.0\"?><html><head>" LINK "</head><body><h1>Two</h1>\n");
    for (int i = 1; i <= 60; i++) {
        char p[700];
        if (i == 40) adds(&c, "<h2 id=\"part\">A part of two</h2>");
        snprintf(p, sizeof p, "<p class=\"in\">Paragraph %d of the second chapter goes on for a while, so that the "
                 "chapter has a good number of pages: the quick brown fox jumps over the lazy dog, and then, "
                 "since nobody stops it, jumps back again before the dog has even noticed.%s</p>\n", i,
                 i == 50 ? " Here hides the word Xylophone." : "");
        adds(&c, p);
    }
    adds(&c, "</body></html>");
    zip_add(&z, "OEBPS/text/chapter two.xhtml", c.d, c.n);
    free(c.d);
    zip_text(&z, "OEBPS/text/notes.xhtml", XHTML(LINK, "<h1>Notes</h1><p id=\"n1\"><a href=\"one.xhtml#back\">1.</a> "
        "A note about the clocks, and a xylophone.</p>"));
    bytes png = make_png(160, 96);
    zip_add(&z, "OEBPS/images/stripes.png", png.d, png.n);
    free(png.d);
    return zip_done(&z);
}

/* a PDF of n pages, each with its number in large type and a line of text; page 3 is landscape.
   "needle" is on pages 2 and 5. */
static bytes make_pdf(int pages)
{
    bytes p = { 0 };
    size_t *at = calloc((size_t)(2 * pages + 4), sizeof *at);
    char s[512], body[300];
    if (!at) abort();
    adds(&p, "%PDF-1.4\n");
    at[1] = p.n; adds(&p, "1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n");
    at[2] = p.n; adds(&p, "2 0 obj\n<</Type/Pages/Kids[");
    for (int i = 0; i < pages; i++) { snprintf(s, sizeof s, "%d 0 R ", 4 + 2 * i); adds(&p, s); }
    snprintf(s, sizeof s, "]/Count %d>>\nendobj\n", pages);
    adds(&p, s);
    at[3] = p.n; adds(&p, "3 0 obj\n<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>\nendobj\n");
    for (int i = 0; i < pages; i++) {
        int w = i == 2 ? 792 : 612, h = i == 2 ? 612 : 792, id = 4 + 2 * i;
        at[id] = p.n;
        snprintf(s, sizeof s, "%d 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 %d %d]/Contents %d 0 R"
                 "/Resources<</Font<</F 3 0 R>>>>>>\nendobj\n", id, w, h, id + 1);
        adds(&p, s);
        at[id + 1] = p.n;
        snprintf(body, sizeof body, "0.1 0.3 0.7 rg 0 %d %d 40 re f 0 g BT /F 160 Tf 180 360 Td (%d) Tj ET "
                 "BT /F 18 Tf 72 200 Td (This is page %d of the sample%s.) Tj ET", h - 40, w, i + 1, i + 1,
                 i == 1 || i == 4 ? ", with a Needle in it" : "");
        snprintf(s, sizeof s, "%d 0 obj\n<</Length %d>>\nstream\n", id + 1, (int)strlen(body));
        adds(&p, s); adds(&p, body); adds(&p, "\nendstream\nendobj\n");
    }
    size_t xref = p.n;
    int n = 2 * pages + 4;
    snprintf(s, sizeof s, "xref\n0 %d\n0000000000 65535 f \n", n);
    adds(&p, s);
    for (int i = 1; i < n; i++) { snprintf(s, sizeof s, "%010lu 00000 n \n", (unsigned long)at[i]); adds(&p, s); }
    snprintf(s, sizeof s, "trailer\n<</Size %d/Root 1 0 R>>\nstartxref\n%lu\n%%%%EOF\n", n, (unsigned long)xref);
    adds(&p, s);
    free(at);
    return p;
}
#endif
