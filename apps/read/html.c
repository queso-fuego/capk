/* A chapter's XHTML into text: paragraphs, and runs of one style. The parser takes what it gets:
 * a missing end tag, an unknown name or a stray < costs some looks, never the text. Of CSS it
 * knows what tells a reader something (bold, italic, centered, indented, hidden, a new page), for
 * selectors of an element, a class, or both; sizes, fonts and colors are the reader's choice. */
#include "epub.h"
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 200                   /* elements open at once; deeper ones keep the last style */
#define BUCKETS 256

/* room for one more in a growing array: 1, or 0 without memory */
static int room(void **d, int n, size_t each)
{
    if (n & (n - 1) || n == 1) return 1;                /* full at 0, 2, 4, 8... */
    void *more = realloc(*d, (size_t)(n ? 2 * n : 2) * each);
    if (more) *d = more;
    return more != NULL;
}

static int space(int c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static char *copy(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}

/* ------------------------------------------------------------------ XML */

static int put_utf8(char *d, unsigned c)
{
    if (c < 0x80) { d[0] = (char)c; return 1; }
    if (c < 0x800) { d[0] = (char)(0xc0 | c >> 6); d[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) {
        d[0] = (char)(0xe0 | c >> 12); d[1] = (char)(0x80 | (c >> 6 & 63)); d[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    d[0] = (char)(0xf0 | c >> 18); d[1] = (char)(0x80 | (c >> 12 & 63));
    d[2] = (char)(0x80 | (c >> 6 & 63)); d[3] = (char)(0x80 | (c & 63));
    return 4;
}

static const char latin1[] =            /* U+00A0 to U+00FF */
    "nbsp iexcl cent pound curren yen brvbar sect uml copy ordf laquo not shy reg macr deg plusmn "
    "sup2 sup3 acute micro para middot cedil sup1 ordm raquo frac14 frac12 frac34 iquest Agrave "
    "Aacute Acirc Atilde Auml Aring AElig Ccedil Egrave Eacute Ecirc Euml Igrave Iacute Icirc Iuml "
    "ETH Ntilde Ograve Oacute Ocirc Otilde Ouml times Oslash Ugrave Uacute Ucirc Uuml Yacute THORN "
    "szlig agrave aacute acirc atilde auml aring aelig ccedil egrave eacute ecirc euml igrave iacute "
    "icirc iuml eth ntilde ograve oacute ocirc otilde ouml divide oslash ugrave uacute ucirc uuml "
    "yacute thorn yuml ";
static const struct { char name[8]; uint16_t c; } named[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
    { "ndash", 0x2013 }, { "mdash", 0x2014 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 },
    { "sbquo", 0x201a }, { "ldquo", 0x201c }, { "rdquo", 0x201d }, { "bdquo", 0x201e },
    { "hellip", 0x2026 }, { "bull", 0x2022 }, { "dagger", 0x2020 }, { "Dagger", 0x2021 },
    { "lsaquo", 0x2039 }, { "rsaquo", 0x203a }, { "euro", 0x20ac }, { "trade", 0x2122 },
    { "ensp", 0x2002 }, { "emsp", 0x2003 }, { "thinsp", 0x2009 }, { "zwnj", 0x200c }, { "zwj", 0x200d },
    { "OElig", 0x152 }, { "oelig", 0x153 }, { "Scaron", 0x160 }, { "scaron", 0x161 }, { "Yuml", 0x178 },
    { "fnof", 0x192 }, { "circ", 0x2c6 }, { "tilde", 0x2dc }, { "permil", 0x2030 }, { "prime", 0x2032 },
    { "Prime", 0x2033 }, { "minus", 0x2212 }, { "le", 0x2264 }, { "ge", 0x2265 }, { "ne", 0x2260 },
    { "asymp", 0x2248 }, { "infin", 0x221e }, { "radic", 0x221a }, { "sum", 0x2211 }, { "part", 0x2202 },
    { "int", 0x222b }, { "larr", 0x2190 }, { "uarr", 0x2191 }, { "rarr", 0x2192 }, { "darr", 0x2193 },
    { "harr", 0x2194 }, { "alpha", 0x3b1 }, { "beta", 0x3b2 }, { "gamma", 0x3b3 }, { "delta", 0x3b4 },
    { "Delta", 0x394 }, { "epsilon", 0x3b5 }, { "theta", 0x3b8 }, { "lambda", 0x3bb }, { "mu", 0x3bc },
    { "pi", 0x3c0 }, { "rho", 0x3c1 }, { "sigma", 0x3c3 }, { "Sigma", 0x3a3 }, { "tau", 0x3c4 },
    { "phi", 0x3c6 }, { "omega", 0x3c9 }, { "Omega", 0x3a9 }, { "deg", 0xb0 },
};

/* the character of the reference at s ("&eacute;", "&#233;", "&#xe9;") and its length in *n;
   0 if it is none */
static unsigned reference(const char *s, const char *end, int *n)
{
    int k = 1;
    while (s + k < end && k < 12 && s[k] != ';' && s[k] != '&' && !space(s[k])) k++;
    if (s + k >= end || s[k] != ';' || k < 2) return 0;
    *n = k + 1;
    if (s[1] == '#') {
        int hex = s[2] == 'x' || s[2] == 'X';
        unsigned c = 0;
        for (int i = hex ? 3 : 2; i < k; i++) {
            int d = lower(s[i]);
            d = d >= '0' && d <= '9' ? d - '0' : hex && d >= 'a' && d <= 'f' ? d - 'a' + 10 : 99;
            if (d == 99) return 0;
            c = c * (hex ? 16 : 10) + (unsigned)d;
            if (c > 0x10ffff) return 0xfffd;
        }
        static const uint16_t cp1252[32] = {    /* 128 to 159, as old tools wrote them */
            0x20ac, 0xfffd, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039,
            0x152, 0xfffd, 0x17d, 0xfffd, 0xfffd, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
            0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0xfffd, 0x17e, 0x178 };
        if (c >= 128 && c < 160) return cp1252[c - 128];
        return !c || (c >= 0xd800 && c < 0xe000) ? 0xfffd : c;
    }
    for (size_t i = 0; i < sizeof named / sizeof *named; i++)
        if (!strncmp(named[i].name, s + 1, (size_t)k - 1) && !named[i].name[k - 1]) return named[i].c;
    unsigned c = 0xa0;
    for (const char *p = latin1; *p; p += strcspn(p, " ") + 1, c++)
        if (!strncmp(p, s + 1, (size_t)k - 1) && p[k - 1] == ' ') return c;
    return 0;
}

static int unescape(const char *s, int len, int raw, char *out)
{
    const char *end = s + len;
    int k = 0, n;
    while (s < end) {
        unsigned c = !raw && *s == '&' ? reference(s, end, &n) : 0;
        if (c) { k += put_utf8(out + k, c); s += n; }   /* never longer than the reference */
        else out[k++] = *s++;
    }
    return k;
}
int xml_text(const xml *x, char *out) { return unescape(x->text, x->len, x->raw, out); }

/* where s has find, or NULL */
static const char *seek(const char *s, const char *end, const char *find)
{
    size_t n = strlen(find);
    for (; (size_t)(end - s) >= n; s++) {
        if (!(s = memchr(s, *find, (size_t)(end - s)))) return NULL;
        if ((size_t)(end - s) >= n && !memcmp(s, find, n)) return s;
    }
    return NULL;
}

int xml_next(xml *x)
{
    x->raw = x->empty = 0;
    for (;;) {
        const char *s = x->s, *end = x->end, *e;
        if (s >= end) return x->type = XML_END;
        size_t left = (size_t)(end - s);
        if (*s != '<' || left < 2 ||
            (s[1] != '!' && s[1] != '?' && s[1] != '/' && !(lower(s[1]) >= 'a' && lower(s[1]) <= 'z'))) {
            e = memchr(s + 1, '<', left - 1);
            x->text = s;
            x->s = e ? e : end;
            x->len = (int)(x->s - s);
            return x->type = XML_TEXT;
        }
        if (left > 9 && !memcmp(s, "<![CDATA[", 9)) {
            e = seek(s, end, "]]>");
            x->text = s + 9;
            x->len = (int)((e ? e : end) - x->text);
            x->s = e ? e + 3 : end;
            x->raw = 1;
            return x->type = XML_TEXT;
        }
        if (s[1] == '!' || s[1] == '?') {               /* a comment, <!DOCTYPE>, <?xml?> */
            int comment = left > 4 && !memcmp(s, "<!--", 4);
            e = comment ? seek(s + 4, end, "-->") : memchr(s, '>', left);
            x->s = e ? e + (comment ? 3 : 1) : end;
            continue;
        }
        x->type = s[1] == '/' ? XML_CLOSE : XML_OPEN;
        s += x->type == XML_CLOSE ? 2 : 1;
        size_t k = 0;
        for (; s < end && !space(*s) && *s != '>' && *s != '/'; s++) {
            if (*s == ':') k = 0;
            else if (k < sizeof x->name - 1) x->name[k++] = (char)lower(*s);
        }
        x->name[k] = 0;
        x->text = s;
        int quote = 0;
        for (; s < end && (quote || *s != '>'); s++)
            if (quote ? *s == quote : *s == '"' || *s == '\'') quote = quote ? 0 : *s;
        x->len = (int)(s - x->text);
        x->empty = x->len && s[-1] == '/';
        x->s = s < end ? s + 1 : end;
        return x->type;
    }
}

char *xml_attr(const xml *x, const char *name)
{
    const char *s = x->text, *end = s + x->len;
    size_t n = strlen(name);
    while (s < end) {
        while (s < end && (space(*s) || *s == '/')) s++;
        const char *at = s;
        while (s < end && *s != '=' && !space(*s)) s++;
        size_t k = (size_t)(s - at);
        while (s < end && space(*s)) s++;
        if (s >= end || *s != '=') continue;            /* it has no value */
        s++;
        while (s < end && space(*s)) s++;
        int quote = s < end && (*s == '"' || *s == '\'') ? *s++ : 0;
        const char *v = s;
        while (s < end && (quote ? *s != quote : !space(*s))) s++;
        if (k == n && !strncasecmp(at, name, n)) {
            char *d = malloc((size_t)(s - v) + 1);
            if (d) d[unescape(v, (int)(s - v), 0, d)] = 0;
            return d;
        }
        if (quote && s < end) s++;
    }
    return NULL;
}

static int valid_utf8(const unsigned char *s, size_t n)
{
    for (size_t i = 0; i < n; ) {
        int k = s[i] < 0x80 ? 0 : s[i] >= 0xc2 && s[i] < 0xe0 ? 1 : s[i] >> 4 == 14 ? 2
              : s[i] >= 0xf0 && s[i] < 0xf5 ? 3 : -1;
        if (k < 0 || i + (size_t)k >= n + (k == 0)) return 0;
        for (i++; k; k--, i++) if (s[i] >> 6 != 2) return 0;
    }
    return 1;
}

char *xml_utf8(char *d, size_t *size)
{
    unsigned char *s = (unsigned char *)d;
    size_t n = *size, k = 0;
    int wide = n >= 2 && ((s[0] == 0xff && s[1] == 0xfe) || (s[0] == 0xfe && s[1] == 0xff));
    if (!wide && valid_utf8(s, n)) return d;
    char *o = malloc(3 * n + 1);
    if (!o) { free(d); return NULL; }
    if (wide) {                                         /* UTF-16 */
        int big = s[0] == 0xfe;
        for (size_t i = 2; i + 1 < n; i += 2) {
            unsigned c = (unsigned)(s[i + (size_t)!big] << 8 | s[i + (size_t)big]), c2;
            if (c >= 0xd800 && c < 0xdc00 && i + 3 < n) {
                c2 = (unsigned)(s[i + 2 + (size_t)!big] << 8 | s[i + 2 + (size_t)big]);
                if (c2 >= 0xdc00 && c2 < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10 | (c2 - 0xdc00)); i += 2; }
            }
            k += (size_t)put_utf8(o + k, c >= 0xd800 && c < 0xe000 ? 0xfffd : c);
        }
    } else {                                            /* taken as Windows-1252 */
        for (size_t i = 0; i < n; i++) {
            char ref[8] = "&#128;";
            int len;
            unsigned c = s[i];
            if (c >= 128 && c < 160) {
                ref[2] = '1'; ref[3] = (char)('0' + c / 10 % 10); ref[4] = (char)('0' + c % 10);
                c = reference(ref, ref + 6, &len);
            }
            k += (size_t)put_utf8(o + k, c);
        }
    }
    o[k] = 0;
    *size = k;
    free(d);
    return o;
}

/* ------------------------------------------------------------------ CSS */

enum { KEEP = 0, NO = 1, YES = 2 };     /* what a rule says of something */
typedef struct { uint8_t bold, italic, hidden, new_page, indent, pre, align; } looks;  /* align: 1 + LEFT... */
typedef struct rule {
    struct rule *next;                  /* in its bucket, the later ones after */
    char *el, *cls;                     /* either may be NULL, not both */
    looks l;
} rule;
typedef struct { rule *first[BUCKETS], *last[BUCKETS]; int n; } sheet;

static unsigned hash(const char *s, size_t n)
{
    unsigned h = 5381;
    while (n--) h = h * 33 ^ (unsigned char)*s++;
    return h % BUCKETS;
}

static int word(const char *v, size_t n, const char *find)     /* does the value have this word? */
{
    size_t k = strlen(find);
    for (size_t i = 0; i + k <= n; i++)
        if (!strncasecmp(v + i, find, k) && (i + k == n || space(v[i + k]) || v[i + k] == '!')) return 1;
    return 0;
}

/* "name: value; ..." from s to end */
static void declare(const char *s, const char *end, looks *l)
{
    while (s < end) {
        const char *stop = memchr(s, ';', (size_t)(end - s));
        if (!stop) stop = end;
        while (s < stop && space(*s)) s++;
        const char *colon = memchr(s, ':', (size_t)(stop - s));
        if (colon) {
            size_t k = (size_t)(colon - s);
            while (k && space(s[k - 1])) k--;
            const char *v = colon + 1;
            while (v < stop && space(*v)) v++;
            size_t n = (size_t)(stop - v);
#define IS(name) (k == sizeof name - 1 && !strncasecmp(s, name, k))
            if (IS("font-weight"))
                l->bold = word(v, n, "bold") || word(v, n, "bolder") || (n > 2 && *v >= '6' && *v <= '9') ? YES : NO;
            else if (IS("font-style")) l->italic = word(v, n, "italic") || word(v, n, "oblique") ? YES : NO;
            else if (IS("display")) l->hidden = word(v, n, "none") ? YES : NO;
            else if (IS("page-break-before") || IS("break-before"))
                l->new_page = word(v, n, "always") || word(v, n, "page") || word(v, n, "left") ||
                              word(v, n, "right") ? YES : NO;
            else if (IS("text-indent")) l->indent = n && *v >= '0' && *v <= '9' && strtod(v, NULL) > 0 ? YES : NO;
            else if (IS("white-space")) l->pre = n > 2 && !strncasecmp(v, "pre", 3) ? YES : NO;
            else if (IS("text-align"))
                l->align = word(v, n, "center") ? 1 + CENTER : word(v, n, "right") || word(v, n, "end") ? 1 + RIGHT
                                                                                                        : 1 + LEFT;
#undef IS
        }
        s = stop + 1;
    }
}

/* "h1.title, p" from s to end: a rule for each selector that is an element, a class or both */
static void add_rules(sheet *c, const char *s, const char *end, const looks *l)
{
    while (s < end) {
        const char *stop = memchr(s, ',', (size_t)(end - s)), *next = stop ? stop + 1 : end;
        if (!stop) stop = end;
        while (s < stop && space(*s)) s++;
        while (stop > s && space(stop[-1])) stop--;
        int dots = 0, ok = stop > s && stop - s < 200;
        const char *dot = NULL;
        for (const char *p = s; p < stop && ok; p++) {
            if (*p == '.') { dots++; dot = p; }
            else if (!(lower(*p) >= 'a' && lower(*p) <= 'z') && !(*p >= '0' && *p <= '9') && *p != '-' &&
                     *p != '_' && !(*p & 0x80)) ok = 0;
        }
        rule *r = ok && dots < 2 && (!dot || dot + 1 < stop) && c->n < 50000 ? calloc(1, sizeof *r) : NULL;
        if (r) {
            size_t k = (size_t)((dot ? dot : stop) - s);
            if (k) r->el = copy(s, k);
            for (char *p = r->el; p && *p; p++) *p = (char)lower(*p);
            if (dot) r->cls = copy(dot + 1, (size_t)(stop - dot - 1));
            r->l = *l;
            const char *key = r->cls ? r->cls : r->el;
            if (!key || (k && !r->el)) { free(r->el); free(r->cls); free(r); return; }
            unsigned h = hash(key, strlen(key));
            if (c->last[h]) c->last[h]->next = r;
            else c->first[h] = r;
            c->last[h] = r;
            c->n++;
        }
        s = next;
    }
}

static void css_parse(sheet *c, char *s, size_t n)
{
    for (char *p = s, *e; (p = strstr(p, "/*")); p = e) {       /* comments become spaces */
        e = strstr(p + 2, "*/");
        e = e ? e + 2 : s + n;
        memset(p, ' ', (size_t)(e - p));
    }
    const char *end = s + n, *p = s;
    while (p < end) {
        const char *open = memchr(p, '{', (size_t)(end - p));
        const char *semi = memchr(p, ';', (size_t)((open ? open : end) - p));
        while (p < end && space(*p)) p++;
        if (p < end && *p == '@' && semi) { p = semi + 1; continue; }          /* @import ...; */
        if (!open) return;
        if (*p == '@') {                                /* @media and the like: not looked into */
            int depth = 1;
            for (p = open + 1; p < end && depth; p++) depth += (*p == '{') - (*p == '}');
            continue;
        }
        const char *close = memchr(open, '}', (size_t)(end - open));
        if (!close) close = end;
        looks l = { 0 };
        declare(open + 1, close, &l);
        static const looks nothing;
        if (memcmp(&l, &nothing, sizeof l)) add_rules(c, p, open, &l);
        p = close + 1;
    }
}

static void css_free(sheet *c)
{
    for (int i = 0; i < BUCKETS; i++)
        for (rule *r = c->first[i], *next; r; r = next) {
            next = r->next;
            free(r->el);
            free(r->cls);
            free(r);
        }
}

static void mix(looks *to, const looks *l)
{
    uint8_t *d = (uint8_t *)to;
    const uint8_t *s = (const uint8_t *)l;
    for (size_t i = 0; i < sizeof *l; i++) if (s[i]) d[i] = s[i];
}

/* what the sheet says of an element: rules for its name, then for its classes, then for both */
static void look_up(const sheet *c, const char *el, const char *classes, looks *l)
{
    for (const rule *r = c->first[hash(el, strlen(el))]; r; r = r->next)
        if (!r->cls && !strcmp(r->el, el)) mix(l, &r->l);
    for (int both = 0; both < 2 && classes; both++)
        for (const char *s = classes; *s; ) {
            while (space(*s)) s++;
            size_t n = strcspn(s, " \t\r\n\f");
            for (const rule *r = n ? c->first[hash(s, n)] : NULL; r; r = r->next)
                if (r->cls && strlen(r->cls) == n && !memcmp(r->cls, s, n) &&
                    (both ? r->el && !strcmp(r->el, el) : !r->el)) mix(l, &r->l);
            s += n;
        }
}

/* ------------------------------------------------------------------ the chapter */

typedef struct {                        /* what holds inside an element */
    char name[24];
    uint8_t style, heading, align, depth, pre, indent, hidden, block;
    int link, item;                     /* item: -1 no list, -2 bullets, else the last number */
} state;

typedef struct {
    doc *d;
    int cap, failed;
    state st[MAX_DEPTH];
    int n, over;                        /* open elements, and those past MAX_DEPTH */
    int in_para, gap;                   /* gap: a space to come, if more text does */
    int new_page, tight;                /* for the paragraph to come */
    char marker[16];                    /* the bullet or number to come */
    sheet css;
} parser;

static void put(parser *p, const char *s, int n)
{
    doc *d = p->d;
    if (d->len + n + 1 > p->cap) {
        int cap = 2 * p->cap + n + 1024;
        char *more = realloc(d->text, (size_t)cap);
        if (!more) { p->failed = 1; return; }
        d->text = more;
        p->cap = cap;
    }
    memcpy(d->text + d->len, s, (size_t)n);
    d->len += n;
    d->text[d->len] = 0;
}

static para *new_para(parser *p)
{
    doc *d = p->d;
    const state *s = &p->st[p->n - 1];
    if (!room((void **)&d->p, d->np, sizeof *d->p)) { p->failed = 1; return NULL; }
    para *q = &d->p[d->np++];
    memset(q, 0, sizeof *q);
    q->from = q->to = d->len;
    q->heading = s->heading;
    q->align = s->align;
    q->depth = s->depth;
    q->pre = s->pre;
    q->indent = s->indent;
    q->new_page = (uint8_t)(p->new_page && d->np > 1);
    q->tight = (uint8_t)(p->tight && d->np > 1);
    p->new_page = p->tight = 0;
    return q;
}

static void end_para(parser *p)
{
    p->gap = 0;
    if (!p->in_para) return;
    p->in_para = 0;
    p->d->p[p->d->np - 1].to = p->d->len;
    put(p, "\n", 1);
}

static void styled(parser *p)           /* a run starts here, if the style is another */
{
    doc *d = p->d;
    const state *s = &p->st[p->n - 1];
    if (d->nr && d->r[d->nr - 1].style == s->style && d->r[d->nr - 1].link == s->link) return;
    if (d->nr && d->r[d->nr - 1].at == d->len) d->nr--;         /* it never got any text */
    if (d->nr && d->r[d->nr - 1].style == s->style && d->r[d->nr - 1].link == s->link) return;
    if (!room((void **)&d->r, d->nr, sizeof *d->r)) { p->failed = 1; return; }
    d->r[d->nr++] = (run){ d->len, s->link, s->style };
}

static int begin_text(parser *p)        /* in a paragraph, ready for text */
{
    if (!p->in_para) {
        para *q = new_para(p);
        if (!q) return 0;
        p->in_para = 1;
        p->gap = 0;
        styled(p);
        if (*p->marker) {
            q->marker = (uint8_t)strlen(p->marker);
            put(p, p->marker, q->marker);
            *p->marker = 0;
        }
    }
    if (p->gap) put(p, " ", 1);         /* in the style before: an underline or a link ends there */
    p->gap = 0;
    styled(p);
    return !p->failed;
}

static void add_text(parser *p, const char *s, int n)
{
    const state *st = &p->st[p->n - 1];
    if (st->hidden) return;
    for (const char *end = s + n; s < end && !p->failed; ) {
        if (st->pre) {
            const char *nl = memchr(s, '\n', (size_t)(end - s)), *e = nl ? nl : end;
            if (e > s || (nl && p->in_para)) {
                const char *e2 = e > s && e[-1] == '\r' ? e - 1 : e;
                if (!begin_text(p)) return;
                for (; s < e2; s++) {
                    if (*s == '\t') put(p, "    ", 4);
                    else put(p, s, 1);
                }
            }
            if (nl) {                   /* each line a paragraph; an empty one keeps its place */
                if (!p->in_para && p->d->np && p->d->p[p->d->np - 1].pre && begin_text(p)) put(p, " ", 1);
                end_para(p);
                p->tight = p->d->np && p->d->p[p->d->np - 1].pre;
            }
            s = nl ? nl + 1 : end;
            continue;
        }
        if (space(*s)) {
            if (p->in_para) p->gap = 1;
            s++;
            continue;
        }
        /* dropped: the soft hyphen, zero-width space and byte order mark */
        if (end - s >= 2 && !memcmp(s, "\xc2\xad", 2)) { s += 2; continue; }
        if (end - s >= 3 && (!memcmp(s, "\xe2\x80\x8b", 3) || !memcmp(s, "\xef\xbb\xbf", 3))) { s += 3; continue; }
        const char *e = s + 1;
        while (e < end && !space(*e) && (unsigned char)*e != 0xc2 && (unsigned char)*e != 0xe2 &&
               (unsigned char)*e != 0xef) e++;
        if (!begin_text(p)) return;
        put(p, s, (int)(e - s));
        s = e;
    }
}

static int one_of(const char *name, const char *list)          /* list: " p div h1 " */
{
    char w[32] = " ";
    strcat(strcat(w, name), " ");                               /* name is at most 23 */
    return strstr(list, w) != NULL;
}

static void pop(parser *p)
{
    if (p->st[--p->n].block) end_para(p);
}

static void close_tag(parser *p, const char *name)
{
    if (p->over) { p->over--; return; }
    int i = p->n - 1;
    while (i > 0 && strcmp(p->st[i].name, name)) i--;
    if (i) while (p->n > i) pop(p);
}

static void open_tag(parser *p, const xml *x)
{
    const char *el = x->name;
    doc *d = p->d;
    if (one_of(el, " p li dt dd tr td th ")) {          /* end one that was left open */
        const char *last = p->st[p->n - 1].name;
        if (!strcmp(last, el) || (!strcmp(el, "dt") && !strcmp(last, "dd")) ||
            (!strcmp(el, "dd") && !strcmp(last, "dt"))) pop(p);
    }
    char *id = xml_attr(x, "id");
    if (!id && !strcmp(el, "a")) id = xml_attr(x, "name");
    if (id) {
        if (room((void **)&d->id, d->nids, sizeof *d->id)) d->id[d->nids++] = (anchor){ d->len, id };
        else free(id);
    }
    if (p->n == MAX_DEPTH) { if (!x->empty) p->over++; return; }

    state s = p->st[p->n - 1];
    memcpy(s.name, el, sizeof s.name);
    s.block = (uint8_t)one_of(el, " p div h1 h2 h3 h4 h5 h6 ul ol li dl dt dd blockquote pre table tr td th "
        "caption section article header footer aside nav figure figcaption hr body main address center form "
        "fieldset details summary hgroup ");
    looks l = { 0 };
    if (el[0] == 'h' && el[1] >= '1' && el[1] <= '6' && !el[2]) {
        s.heading = (uint8_t)(el[1] - '0');
        l.bold = YES;
    }
    if (one_of(el, " b strong th dt ")) l.bold = YES;
    if (one_of(el, " i em cite dfn var address ")) l.italic = YES;
    if (one_of(el, " center ")) l.align = 1 + CENTER;
    if (one_of(el, " head script style title template rt rp audio video object math ")) l.hidden = YES;
    char *classes = xml_attr(x, "class"), *style = xml_attr(x, "style"), *align = xml_attr(x, "align");
    look_up(&p->css, el, classes, &l);
    if (align && !strcasecmp(align, "center")) l.align = 1 + CENTER;
    if (style) declare(style, style + strlen(style), &l);
    free(classes);
    free(style);
    free(align);

    if (l.bold) s.style = (uint8_t)(l.bold == YES ? s.style | BOLD : s.style & ~BOLD);
    if (l.italic) s.style = (uint8_t)(l.italic == YES ? s.style | ITALIC : s.style & ~ITALIC);
    if (one_of(el, " code tt kbd samp pre ")) s.style |= MONO;
    if (!strcmp(el, "small")) s.style |= SMALL;
    if (!strcmp(el, "sup")) s.style |= SUPER;
    if (!strcmp(el, "sub")) s.style |= SUB;
    if (l.align) s.align = (uint8_t)(l.align - 1);
    if (l.indent) s.indent = l.indent == YES;
    if (l.pre) s.pre = l.pre == YES;
    if (!strcmp(el, "pre")) s.pre = 1;
    if (l.hidden == YES) s.hidden = 1;
    if (one_of(el, " ul ol blockquote dd ") && s.depth < 8) s.depth++;
    if (!strcmp(el, "ul")) s.item = -2;
    if (!strcmp(el, "ol")) {
        char *start = xml_attr(x, "start");
        long at = start ? strtol(start, NULL, 10) : 1;
        s.item = at > 0 && at < 100000 ? (int)at - 1 : 0;
        free(start);
    }
    if (s.block) {
        end_para(p);
        p->tight = 0;
        if (l.new_page == YES) p->new_page = 1;
    }
    if (!strcmp(el, "li") && !s.hidden) {
        int *item = NULL;                       /* the count is kept with the list itself */
        for (int i = p->n - 1; i > 0 && !item; i--) if (one_of(p->st[i].name, " ul ol ")) item = &p->st[i].item;
        if (item && *item >= 0) {
            char num[12];
            int k = 0, v = ++*item;
            do num[k++] = (char)('0' + v % 10); while (v /= 10);
            for (int i = 0; i < k; i++) p->marker[i] = num[k - 1 - i];
            memcpy(p->marker + k, ". ", 3);
        } else if (item) {
            strcpy(p->marker, "\xe2\x80\xa2 ");
        }
    }
    if (!strcmp(el, "a")) {
        char *href = xml_attr(x, "href");
        if (href && room((void **)&d->link, d->nlinks, sizeof *d->link)) {
            s.link = d->nlinks;
            d->link[d->nlinks++] = href;
        } else {
            free(href);
        }
    }
    if (!s.hidden && !strcmp(el, "br")) {
        if (p->in_para) end_para(p);
        else if (d->np && begin_text(p)) { put(p, " ", 1); end_para(p); }       /* an empty line */
        p->tight = 1;
        return;
    }
    if (!s.hidden && !strcmp(el, "hr")) {
        para *q = new_para(p);
        if (q) { q->rule = 1; put(p, "\n", 1); }
        return;
    }
    if (!s.hidden && one_of(el, " img image ")) {
        char *src = xml_attr(x, !strcmp(el, "img") ? "src" : "xlink:href");
        if (!src) src = xml_attr(x, "href");
        if (src && begin_text(p) && room((void **)&d->pic, d->npics, sizeof *d->pic)) {
            d->pic[d->npics++] = (picture){ d->len, src };
            put(p, OBJECT, 3);
        } else {
            free(src);
        }
    }
    if (x->empty || one_of(el, " img meta link input col wbr area base embed param source track ")) {
        if (s.block) end_para(p);
        return;
    }
    p->st[p->n++] = s;
}

doc *html_parse(const char *s, size_t n, char *(*css)(void *user, const char *href), void *user)
{
    parser *p = calloc(1, sizeof *p);
    doc *d = calloc(1, sizeof *d);
    if (!p || !d || n > 64u << 20) { free(p); free(d); return NULL; }
    p->d = d;
    p->n = 1;
    p->st[0].link = p->st[0].item = -1;
    put(p, "", 0);
    styled(p);                          /* so that all text has a run, from 0 on */
    xml x = { .s = s, .end = s + n };
    char *buf = NULL;
    int cap = 0;
    while (!p->failed && xml_next(&x) != XML_END) {
        if (x.type == XML_OPEN) {
            if (!strcmp(x.name, "link")) {
                char *rel = xml_attr(&x, "rel"), *href = xml_attr(&x, "href");
                char *sheet = rel && href && !strcasecmp(rel, "stylesheet") && css ? css(user, href) : NULL;
                if (sheet) css_parse(&p->css, sheet, strlen(sheet));
                free(sheet);
                free(rel);
                free(href);
            } else if (one_of(x.name, " style script ") && !x.empty) {  /* not markup inside */
                int is_style = x.name[1] == 't';
                const char *end = x.s, *close = is_style ? "</style" : "</script";
                while (end < x.end && strncasecmp(end, close, strlen(close))) end++;
                char *sheet = is_style ? copy(x.s, (size_t)(end - x.s)) : NULL;
                if (sheet) css_parse(&p->css, sheet, strlen(sheet));
                free(sheet);
                x.s = end;
            } else {
                open_tag(p, &x);
            }
        } else if (x.type == XML_CLOSE) {
            close_tag(p, x.name);
        } else {
            if (x.len > cap) {
                char *more = realloc(buf, (size_t)(cap = 2 * x.len + 256));
                if (!more) break;
                buf = more;
            }
            add_text(p, buf, xml_text(&x, buf));
        }
    }
    while (p->n > 1) pop(p);
    end_para(p);
    css_free(&p->css);
    free(buf);
    if (p->failed || !d->text) { doc_free(d); d = NULL; }
    free(p);
    return d;
}

void doc_free(doc *d)
{
    if (!d) return;
    for (int i = 0; i < d->nlinks; i++) free(d->link[i]);
    for (int i = 0; i < d->npics; i++) free(d->pic[i].src);
    for (int i = 0; i < d->nids; i++) free(d->id[i].id);
    free(d->link); free(d->pic); free(d->id); free(d->p); free(d->r); free(d->text);
    free(d);
}

int doc_anchor(const doc *d, const char *id)
{
    for (int i = 0; i < d->nids; i++) if (!strcmp(d->id[i].id, id)) return d->id[i].at;
    return -1;
}
