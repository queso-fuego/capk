/* What an EPUB holds: META-INF/container.xml names the package file, which lists the files, the
 * order to read them in, and the table of contents, as XHTML (EPUB 3) or NCX (EPUB 2). */
#include "epub.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CHAPTER (32u << 20)
#define MAX_PICTURE (64u << 20)

static int room(void **d, int n, size_t each)           /* as in html.c */
{
    if (n & (n - 1) || n == 1) return 1;
    void *more = realloc(*d, (size_t)(n ? 2 * n : 2) * each);
    if (more) *d = more;
    return more != NULL;
}

static int hex(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* the path in the zip that href means in the file at base: %20 and ../ worked out, without its
   "#id", which goes to *id, malloc'd, if id is not NULL. NULL if href leads out of the book. */
static char *resolve(const char *base, const char *href, char **id)
{
    if (id) *id = NULL;
    size_t n = strcspn(href, "#"), colon = strcspn(href, ":/?#");
    if (href[colon] == ':') return NULL;                /* http:, mailto: */
    const char *slash = strrchr(base, '/');
    size_t dir = slash && n && *href != '/' ? (size_t)(slash - base) + 1 : n ? 0 : strlen(base), k = 0;
    char *path = malloc(dir + n + 2);
    if (!path) return NULL;
    memcpy(path, base, dir);
    path[dir] = 0;
    if (n) {
        char *d = path + dir;
        for (size_t i = *href == '/'; i < n && href[i] != '?'; i++) {
            int hi = href[i] == '%' && i + 2 < n ? hex(href[i + 1]) : -1, lo = hi >= 0 ? hex(href[i + 2]) : -1;
            if (lo >= 0 && hi * 16 + lo) { *d++ = (char)(hi * 16 + lo); i += 2; }
            else *d++ = href[i];
        }
        *d = 0;
        for (const char *s = path; *s; ) {              /* one name at a time: ., .., or kept */
            size_t len = strcspn(s, "/");
            if (len == 2 && s[0] == '.' && s[1] == '.') {
                if (k) k--;
                while (k && path[k - 1] != '/') k--;
            } else if (len && !(len == 1 && *s == '.')) {
                memmove(path + k, s, len);
                k += len;
                if (s[len]) path[k++] = '/';
            }
            s += len + (s[len] == '/');
        }
        path[k] = 0;
    }
    if (id && href[n] == '#' && href[n + 1]) {
        if ((*id = strdup(href + n + 1))) {
            char *d = *id;
            for (const char *s = *id; *s; s++) {
                int hi = *s == '%' ? hex(s[1]) : -1, lo = hi >= 0 ? hex(s[2]) : -1;
                if (lo >= 0 && hi * 16 + lo) { *d++ = (char)(hi * 16 + lo); s += 2; }
                else *d++ = *s;
            }
            *d = 0;
        }
    }
    return path;
}

/* a text file of the book, as UTF-8 */
static char *text_file(const zip *z, const char *path, size_t *n)
{
    char *d = zip_read(z, zip_find(z, path), MAX_CHAPTER, 0, n);
    return d ? xml_utf8(d, n) : NULL;
}

/* the text up to the end tag of name, each run of spaces as one, malloc'd; x is past it after */
static char *text_until(xml *x, const char *name)
{
    char *d = calloc(1, 1);
    int len = 0;
    while (d && xml_next(x) != XML_END && !(x->type == XML_CLOSE && !strcmp(x->name, name))) {
        if (x->type != XML_TEXT) continue;
        char *more = realloc(d, (size_t)(len + x->len) + 1);
        if (!more) break;
        d = more;
        len += xml_text(x, d + len);
        d[len] = 0;
    }
    if (!d) return NULL;
    int k = 0;
    for (int i = 0; i < len; i++) {
        int sp = strchr(" \t\r\n", d[i]) != NULL;
        if (!sp) d[k++] = d[i];
        else if (k && d[k - 1] != ' ') d[k++] = ' ';
    }
    if (k && d[k - 1] == ' ') k--;
    d[k] = 0;
    return d;
}

/* ------------------------------------------------------------------ the package */

typedef struct { char *id, *path; int nav, html; } item;

static int chapter_of(const epub *b, const char *path)
{
    for (int i = 0; i < b->nch; i++) if (!strcmp(b->ch[i].path, path)) return i;
    for (int i = 0; i < b->nch; i++) if (!strcasecmp(b->ch[i].path, path)) return i;
    return -1;
}

static void add_contents(epub *b, const char *base, const char *href, char *title, int level)
{
    char *id = NULL, *path = href ? resolve(base, href, &id) : NULL;
    int c = path ? chapter_of(b, path) : -1;
    free(path);
    if (c < 0 || !title || !*title || !room((void **)&b->toc, b->ntoc, sizeof *b->toc)) {
        free(id);
        free(title);
        return;
    }
    b->toc[b->ntoc++] = (contents){ title, id, c, level < 0 ? 0 : level > 5 ? 5 : level };
}

static void read_nav(epub *b, const char *path)         /* EPUB 3: <nav epub:type="toc"><ol><li><a> */
{
    size_t n;
    char *d = text_file(b->z, path, &n);
    if (!d) return;
    xml x = { .s = d, .end = d + n };
    int in = 0, level = -1;
    while (xml_next(&x) != XML_END) {
        if (!strcmp(x.name, "nav")) {
            if (x.type == XML_CLOSE) { in = 0; continue; }
            if (x.type != XML_OPEN) continue;
            char *type = xml_attr(&x, "epub:type"), *role = xml_attr(&x, "role");
            in = !b->ntoc && ((type && strstr(type, "toc")) || (role && !strcmp(role, "doc-toc")));
            level = -1;
            free(type);
            free(role);
        } else if (in && x.type != XML_TEXT && !strcmp(x.name, "ol")) {
            level += x.type == XML_OPEN ? 1 : -1;
        } else if (in && x.type == XML_OPEN && !strcmp(x.name, "a") && !x.empty) {
            char *href = xml_attr(&x, "href");
            add_contents(b, path, href, text_until(&x, "a"), level);
            free(href);
        }
    }
    free(d);
}

static void read_ncx(epub *b, const char *path)         /* EPUB 2: navPoints inside navPoints */
{
    size_t n;
    char *d = text_file(b->z, path, &n), *title = NULL;
    if (!d) return;
    xml x = { .s = d, .end = d + n };
    int level = -1;
    while (xml_next(&x) != XML_END) {
        if (x.type == XML_TEXT) continue;
        if (!strcmp(x.name, "navpoint")) {
            level += x.type == XML_OPEN ? 1 : -1;
            free(title);
            title = NULL;
        } else if (level >= 0 && x.type == XML_OPEN && !strcmp(x.name, "text") && !x.empty) {
            free(title);
            title = text_until(&x, "text");
        } else if (level >= 0 && x.type == XML_OPEN && !strcmp(x.name, "content")) {
            char *src = xml_attr(&x, "src");
            add_contents(b, path, src, title, level);
            title = NULL;
            free(src);
        }
    }
    free(title);
    free(d);
}

/* 1 if some file is encrypted as a whole (DRM): fonts scrambled in the two usual ways are fine */
static int locked(const zip *z)
{
    size_t n;
    char *d = text_file(z, "META-INF/encryption.xml", &n);
    if (!d) return 0;
    int yes = 0;
    xml x = { .s = d, .end = d + n };
    while (xml_next(&x) != XML_END) {
        if (x.type != XML_OPEN || strcmp(x.name, "encryptionmethod")) continue;
        char *how = xml_attr(&x, "Algorithm");
        if (how && !strstr(how, "idpf.org/2008/embedding") && !strstr(how, "ns.adobe.com/pdf/enc#RC")) yes = 1;
        free(how);
    }
    free(d);
    return yes;
}

static char *package_path(const zip *z)
{
    size_t n;
    char *d = text_file(z, "META-INF/container.xml", &n), *path = NULL;
    xml x = { .s = d, .end = d ? d + n : NULL };
    while (d && !path && xml_next(&x) != XML_END)
        if (x.type == XML_OPEN && !strcmp(x.name, "rootfile")) path = xml_attr(&x, "full-path");
    free(d);
    for (int i = 0; !path && i < z->n; i++) {           /* no container.xml: look for it */
        const char *dot = strrchr(z->e[i].name, '.');
        if (dot && !strcasecmp(dot, ".opf")) path = strdup(z->e[i].name);
    }
    return path;
}

epub *epub_open(const char *path, char *err, size_t en)
{
    epub *b = calloc(1, sizeof *b);
    char *opf = NULL, *d = NULL, *ncx = NULL, *ncx_id = NULL, *nav = NULL;
    item *items = NULL;
    int ni = 0;
    size_t n = 0;
    snprintf(err, en, "out of memory");
    if (!b) return NULL;
    if (!(b->z = zip_open(path))) { snprintf(err, en, "not an EPUB, or a damaged one"); goto bad; }
    if (locked(b->z)) { snprintf(err, en, "copy protected (DRM)"); goto bad; }
    if (!(opf = package_path(b->z)) || !(d = text_file(b->z, opf, &n))) {
        snprintf(err, en, "its list of contents is missing");
        goto bad;
    }
    xml x = { .s = d, .end = d + n };
    while (xml_next(&x) != XML_END) {
        if (x.type != XML_OPEN) continue;
        if ((!strcmp(x.name, "title") || !strcmp(x.name, "creator")) && !x.empty && !b->nch) {
            char **to = x.name[0] == 't' ? &b->title : &b->author;
            char name[24];
            memcpy(name, x.name, sizeof name);
            char *t = text_until(&x, name);
            if (*to || !t || !*t) free(t);
            else *to = t;
        } else if (!strcmp(x.name, "item")) {
            char *href = xml_attr(&x, "href"), *type = xml_attr(&x, "media-type"), *props = xml_attr(&x, "properties");
            item it = { xml_attr(&x, "id"), href ? resolve(opf, href, NULL) : NULL, props && strstr(props, "nav"),
                        !type || strstr(type, "html") || strstr(type, "xml") };
            if (type && strstr(type, "dtbncx") && it.path && !ncx) ncx = strdup(it.path);
            if (it.nav && it.path && !nav) nav = strdup(it.path);
            free(href); free(type); free(props);
            if (it.id && it.path && room((void **)&items, ni, sizeof *items)) items[ni++] = it;
            else { free(it.id); free(it.path); }
        } else if (!strcmp(x.name, "spine")) {
            ncx_id = xml_attr(&x, "toc");
        } else if (!strcmp(x.name, "itemref")) {
            char *ref = xml_attr(&x, "idref");
            for (int i = 0; ref && i < ni; i++) {
                if (strcmp(items[i].id, ref) || !items[i].html) continue;
                int e = zip_find(b->z, items[i].path);
                if (e < 0 || !room((void **)&b->ch, b->nch, sizeof *b->ch)) break;
                char *p = strdup(items[i].path);
                if (!p) break;
                b->ch[b->nch++] = (chapter){ p, e, b->bytes };
                b->bytes += b->z->e[e].size;
                break;
            }
            free(ref);
        }
    }
    if (!b->nch) { snprintf(err, en, "nothing to read in it"); goto bad; }
    for (int i = 0; ncx_id && !ncx && i < ni; i++)
        if (!strcmp(items[i].id, ncx_id)) ncx = strdup(items[i].path);
    if (nav) read_nav(b, nav);
    if (ncx && !b->ntoc) read_ncx(b, ncx);
    if (!b->title) {                                    /* the file's name */
        const char *s = strrchr(path, '/'), *dot;
        s = s ? s + 1 : path;
        dot = strrchr(s, '.');
        b->title = strndup(s, dot && dot > s ? (size_t)(dot - s) : strlen(s));
    }
    if (!b->author) b->author = strdup("");
    if (!b->title || !b->author) { snprintf(err, en, "out of memory"); goto bad; }
    *err = 0;
    goto done;
bad:
    epub_close(b);
    b = NULL;
done:
    for (int i = 0; i < ni; i++) { free(items[i].id); free(items[i].path); }
    free(items); free(opf); free(d); free(ncx); free(ncx_id); free(nav);
    return b;
}

void epub_close(epub *b)
{
    if (!b) return;
    for (int i = 0; i < b->nch; i++) free(b->ch[i].path);
    for (int i = 0; i < b->ntoc; i++) { free(b->toc[i].title); free(b->toc[i].id); }
    free(b->ch); free(b->toc); free(b->title); free(b->author);
    zip_close(b->z);
    free(b);
}

typedef struct { const epub *b; const char *path; } from;

static char *stylesheet(void *user, const char *href)
{
    const from *f = user;
    char *path = resolve(f->path, href, NULL);
    size_t n;
    char *d = path ? text_file(f->b->z, path, &n) : NULL;
    free(path);
    return d;
}

doc *epub_chapter(const epub *b, int i)
{
    if (i < 0 || i >= b->nch) return NULL;
    size_t n;
    char *d = zip_read(b->z, b->ch[i].entry, MAX_CHAPTER, 0, &n);
    if (d) d = xml_utf8(d, &n);
    if (!d) return NULL;
    from f = { b, b->ch[i].path };
    doc *c = html_parse(d, n, stylesheet, &f);
    free(d);
    return c;
}

int epub_link(const epub *b, int i, const char *href, char **id)
{
    char *path = resolve(b->ch[i].path, href, id);
    int c = path ? chapter_of(b, path) : -1;
    free(path);
    if (c < 0) { free(*id); *id = NULL; }
    return c;
}

char *epub_picture(const epub *b, int i, const char *src, int head, size_t *size)
{
    char *path = resolve(b->ch[i].path, src, NULL);
    int e = path ? zip_find(b->z, path) : -1;
    free(path);
    return zip_read(b->z, e, head ? 256u << 10 : MAX_PICTURE, head, size);
}

int picture_size(const void *data, size_t n, int *w, int *h)
{
    const uint8_t *d = data;
#define BE16(p) ((p)[0] << 8 | (p)[1])
#define LE16(p) ((p)[0] | (p)[1] << 8)
    *w = *h = 0;
    if (n >= 24 && !memcmp(d, "\x89PNG", 4)) {
        if (!d[16] && !d[17] && !d[20] && !d[21]) { *w = BE16(d + 18); *h = BE16(d + 22); }
    } else if (n >= 10 && !memcmp(d, "GIF8", 4)) {
        *w = LE16(d + 6);
        *h = LE16(d + 8);
    } else if (n >= 30 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBPVP8", 7)) {
        if (d[15] == ' ') { *w = LE16(d + 26) & 0x3fff; *h = LE16(d + 28) & 0x3fff; }
        else if (d[15] == 'L') {
            *w = 1 + ((d[22] & 0x3f) << 8 | d[21]);
            *h = 1 + ((d[24] & 0x0f) << 10 | d[23] << 2 | d[22] >> 6);
        } else if (d[15] == 'X' && !d[26] && !d[29]) { *w = 1 + LE16(d + 24); *h = 1 + LE16(d + 27); }
    } else if (n >= 4 && d[0] == 0xff && d[1] == 0xd8) {
        for (size_t at = 2; at + 9 < n && d[at] == 0xff; ) {
            int m = d[at + 1];
            if (m == 0xff) { at++; continue; }
            if (m >= 0xc0 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
                *h = BE16(d + at + 5);
                *w = BE16(d + at + 7);
                break;
            }
            at += 2 + (size_t)BE16(d + at + 2);
        }
    }
    return *w > 0 && *h > 0;
}

/* ------------------------------------------------------------------ search */

/* the character at *s as a search takes it: without case, straight quotes, plain spaces */
static unsigned plain(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned c = p[0];
    int n = c < 0xc0 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    if (n > 1) c &= 0x7fu >> n;
    for (int i = 1; i < n; i++) {
        if (p[i] >> 6 != 2) { n = i; break; }
        c = c << 6 | (p[i] & 0x3f);
    }
    *s += n;
    if (c == 0x2018 || c == 0x2019) return '\'';
    if (c == 0x201c || c == 0x201d) return '"';
    if (c == 0xa0 || c == '\n') return ' ';
    if (c == 0x2013 || c == 0x2010 || c == 0x2011) return '-';
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if ((c >= 0xc0 && c <= 0xde && c != 0xd7) || (c >= 0x391 && c <= 0x3a9) || (c >= 0x410 && c <= 0x42f)) return c + 32;
    if (c >= 0x400 && c <= 0x40f) return c + 80;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14a && c <= 0x177)) return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return c & 1 ? c + 1 : c;
    return c;
}

int doc_find(const doc *d, const char *find, int at, int *len)
{
    if (!*find || at < 0) return -1;
    const char *f = find;
    unsigned first = plain(&f);
    for (const char *s = d->text + at, *end = d->text + d->len; s < end; ) {
        const char *start = s, *q = find, *t;
        if (plain(&s) != first) continue;
        for (plain(&q), t = s; *q && t < end; ) if (plain(&q) != plain(&t)) { q = "x"; break; }
        if (!*q) { *len = (int)(t - start); return (int)(start - d->text); }
    }
    return -1;
}
