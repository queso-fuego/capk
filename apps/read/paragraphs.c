#include "paragraphs.h"
#include <stdlib.h>
#include <string.h>

enum { LONGEST = 3000 };                /* bytes of one; a screen reader takes no more than 4000 */

static float high(const capk_pdf_line *l) { float h = l->box.y1 - l->box.y0; return h > 1 ? h : 1; }
static float least(float a, float b) { return a < b ? a : b; }
static float most(float a, float b) { return a > b ? a : b; }

/* from one line to the next one down, the usual way on this page */
static int by_size(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static float usual_gap(const capk_pdf_line *l, int n)
{
    float *gap = malloc((size_t)n * sizeof *gap), usual = 0;
    int k = 0;
    for (int i = 1; i < n && gap; i++) {
        float g = l[i].box.y0 - l[i - 1].box.y1;
        if (g > -high(&l[i]) / 2 && g < 3 * high(&l[i])) gap[k++] = g;
    }
    if (k) { qsort(gap, (size_t)k, sizeof *gap, by_size); usual = gap[k / 2]; }
    free(gap);
    return usual;
}

static unsigned first_char(const char *s) { return capk_utf8_next(&s); }
static unsigned last_char(const char *s)
{
    size_t n = strlen(s);
    while (n > 1 && ((unsigned char)s[n - 1] & 0xc0) == 0x80) n--;
    return n ? first_char(s + n - 1) : 0;
}
static int is_letter(unsigned c) { return (c | 32) - 'a' < 26 || (c >= 0xc0 && c < 0x2000); }
/* Chinese and Japanese have no spaces */
static int is_wide(unsigned c) { return (c >= 0x2e80 && c < 0xac00) || (c >= 0xf900 && c < 0xfb00) || (c >= 0xff00 && c < 0xfff0) || (c >= 0x20000 && c < 0x40000); }
/* a line that breaks a word, which the PDF says or not */
static int is_hyphen(unsigned c) { return c == '-' || c == 0x2010 || c == 0xad || c == 2 || c == 0xfffe; }

static int is_rtl(const char *s)
{
    for (unsigned c; *s; ) {
        c = capk_utf8_next(&s);
        if ((c >= 0x590 && c < 0x900) || (c >= 0xfb1d && c < 0xff00)) return 1;
        if (is_letter(c)) return 0;
    }
    return 0;
}

static int ends_sentence(const char *s)
{
    size_t n = strlen(s);
    while (n && strchr("\"')] ", s[n - 1])) n--;
    if (n > 2 && !memcmp(s + n - 3, "\342\200", 2) && ((unsigned char)s[n - 1] == 0x99 || (unsigned char)s[n - 1] == 0x9d)) n -= 3;   /* curly quotes */
    return n && (strchr(".!?:", s[n - 1]) || (n > 2 && !memcmp(s + n - 3, "\343\200\202", 3)));
}

/* "- this", "3. this", "b) this" */
static int is_item(const char *s)
{
    unsigned c = first_char(s);
    if (c == 0x2022 || c == 0x2023 || c == 0x25e6 || c == 0x25aa || c == 0x25cf || c == 0xf0b7) return 1;
    if (c == '-' || c == '*' || c == 0x2013) return s[strcspn(s, " ")] && strcspn(s, " ") <= 3;
    size_t n = strspn(s, "0123456789");
    if (!n && (c | 32) - 'a' < 26) n = 1;
    return n && n < 4 && (s[n] == '.' || s[n] == ')') && s[n + 1] == ' ';
}

/* whether a paragraph starts with b, the line after a; all: where the one that a is in is so far */
static int starts(const capk_pdf_line *a, const capk_pdf_line *b, const capk_pdf_box *all, float usual)
{
    capk_pdf_box p = a->box, q = b->box;
    if (!memcmp(&p, &q, sizeof p)) return 0;                    /* nobody knows where they are */
    float h = least(high(a), high(b)), gap = q.y0 - p.y1, right = all->x1;
    if (q.y1 <= p.y1 || gap < -h / 2) return 1;                 /* up, to the next column, or beside it */
    if (q.x0 >= p.x1 || q.x1 <= p.x0) return 1;
    if (gap > h * 0.5f && gap > least(usual, h * 1.4f) + h * 0.35f) return 1;
    if (most(high(a), high(b)) > h * 1.6f || is_item(b->text)) return 1;
    if (is_rtl(b->text)) {                                      /* as in a mirror */
        float x = p.x0; p.x0 = -p.x1; p.x1 = -x;
        x = q.x0; q.x0 = -q.x1; q.x1 = -x;
        right = -all->x0;
    }
    float word = (q.x1 - q.x0) * (float)strcspn(b->text, " ") / (float)strlen(b->text);
    float off = p.x0 + p.x1 - q.x0 - q.x1, in = q.x0 - p.x0;
    int middle = off < h && off > -h && (in > h / 3 || in < -h / 3);        /* centered, one under the other */
    if (!middle && q.x0 > p.x0 + h * 0.8f && ends_sentence(a->text)) return 1;          /* b is further in */
    return !middle && p.x1 + word + h < most(right, q.x1);      /* a word more would have gone on a's line */
}

/* s after the n bytes of d, without what cannot be read out; how many there are then */
static size_t add(char *d, size_t n, const char *s)
{
    size_t was = n;
    unsigned end = n ? last_char(d) : 0;
    if (n && !is_hyphen(end) && !(is_wide(end) && is_wide(first_char(s)))) d[n++] = ' ';
    if (n && is_hyphen(end)) {
        size_t before = n - (end < 0x80 ? 1 : end < 0x800 ? 2 : 3);
        d[before] = 0;
        if (!before || !is_letter(last_char(d))) { d[before] = '-'; n = before + 1; d[n++] = ' '; }     /* a dash */
        else if (end == '-' || end == 0x2010) { d[before] = '-'; n = before + 1; }      /* it may belong there */
        else n = before;
    }
    size_t from = n;
    while (*s) {
        const char *next = s;
        unsigned c = capk_utf8_next(&next);
        int hidden = c < 32 || c == 0x7f || c == 0xad || c == 0xfffe || c == 0xfeff || (c >= 0xe000 && c < 0xf900);
        if (hidden && !*next && is_hyphen(c)) hidden = 0;       /* for the next line */
        if (!hidden && !(c == ' ' && n > from && d[n - 1] == ' ')) { memcpy(d + n, s, (size_t)(next - s)); n += (size_t)(next - s); }
        s = next;
    }
    if (n == from) n = was;                                     /* nothing in it */
    d[n] = 0;
    return n;
}

/* no space at its end, nor the mark of a word that goes on */
static size_t finish(char *d, size_t n)
{
    while (n) {
        unsigned c = last_char(d);
        size_t m = c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
        if ((c != ' ' && (!is_hyphen(c) || c == '-' || c == 0x2010)) || m >= n) break;
        d[n -= m] = 0;
    }
    return n;
}

int paragraphs(const capk_pdf_line *line, int n, paragraph **out)
{
    size_t bytes = 1;
    *out = NULL;
    for (int i = 0; i < n; i++) bytes += strlen(line[i].text) + 3;
    paragraph *p = n > 0 ? malloc((size_t)n * sizeof *p + bytes) : NULL;
    if (!p) return 0;
    char *d = (char *)(p + n);
    size_t len = 0;
    int k = 0;
    float usual = usual_gap(line, n);
    for (int i = 0; i < n; i++) {
        if (!line[i].text[0]) continue;
        const capk_pdf_box *b = &line[i].box;
        if (len && (len + strlen(line[i].text) > LONGEST || starts(&line[i - 1], &line[i], &p[k].box, usual))) {
            d += finish(d, len) + 1;
            len = 0;
            k++;
        }
        size_t was = len;
        len = add(d, len, line[i].text);
        if (len == was) continue;
        if (!was) { p[k] = (paragraph){ d, *b }; continue; }
        capk_pdf_box *all = &p[k].box;
        all->x0 = least(all->x0, b->x0);
        all->y0 = least(all->y0, b->y0);
        all->x1 = most(all->x1, b->x1);
        all->y1 = most(all->y1, b->y1);
    }
    if (len) { finish(d, len); k++; }
    if (!k) { free(p); return 0; }
    *out = p;
    return k;
}
