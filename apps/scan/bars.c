/* Barcodes: EAN-13, EAN-8, UPC-A, UPC-E, Code 128 and Code 39. Lines are drawn across the picture
 * eight ways; along each, the brightness goes up and down with the bars, whose edges are where it is
 * half way between a top and the next bottom, to a part of a pixel. The widths between edges are
 * then read from every place where a code could start, both ways round. */
#include "codes.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_LINE = 4096, TEXT = 96 };

typedef struct {
    int n, dark;                        /* dark: the first width is a bar's */
    int turn[MAX_LINE];                 /* the tops and bottoms between the edges */
    float w[MAX_LINE];                  /* widths, from the start of the line to its end */
    float at[MAX_LINE + 1];             /* where they start, and the last one's end */
} widths;
typedef struct { int kind, from, to; char text[TEXT]; } found;      /* the widths from..to - 1 */

/* ------------------------------------------------------------------ EAN and UPC */

/* a digit is four widths, seven modules in all; its other form, G, is the same backwards */
static const char digits[10][5] = { "3211", "2221", "2122", "1411", "1132", "1231", "1114", "1312", "1213", "3112" };

static int near(float w, float want, float slack) { return fabsf(w - want) <= slack; }

/* the digit in four widths of m each module: 0..9, 10..19 in its form G, or -1 */
static int digit(const float *w, float m, int forms)
{
    float sum = w[0] + w[1] + w[2] + w[3], best = 2.3f, next = 9;
    int d = -1;
    if (!near(sum, 7 * m, 1.4f * m)) return -1;
    for (int k = 0; k < 10 * forms; k++) {
        float off = 0;
        for (int i = 0; i < 4; i++) off += fabsf(w[i] * 7 / sum - (float)(digits[k % 10][k < 10 ? i : 3 - i] - '0'));
        if (off < best) { next = best; best = off; d = k; }
        else if (off < next) next = off;
    }
    return next - best > 0.3f ? d : -1;
}

/* n widths of a module each */
static int guard(const float *w, int n, float m)
{
    for (int i = 0; i < n; i++)
        if (!near(w[i], m, 0.65f * m)) return 0;
    return 1;
}

/* the check digit for n digits: they weigh 3 and 1 in turn, from the last */
static int check_digit(const char *d, int n)
{
    int sum = 0;
    for (int i = 0; i < n; i++) sum += (d[n - 1 - i] - '0') * (i % 2 ? 1 : 3);
    return (10 - sum % 10) % 10;
}

static const uint8_t ean13_forms[10] = { 0x00, 0x0b, 0x0d, 0x0e, 0x13, 0x19, 0x1c, 0x15, 0x16, 0x1a };
static const uint8_t upce_forms[10] = { 0x38, 0x34, 0x32, 0x31, 0x2c, 0x26, 0x23, 0x2a, 0x29, 0x25 };

static int read_ean(const float *w, int left, found *f)
{
    /* EAN-13: 3 + 6 x 4 + 5 + 6 x 4 + 3 widths, 95 modules; EAN-8: 4 digits a side, 67 modules */
    for (int half = 6; half >= 4; half -= 2) {
        int n = 11 + 8 * half, forms = 0;
        char t[16];
        if (left <= n) continue;
        float m = 0;
        for (int i = 0; i < n; i++) m += w[i];
        m /= (float)(11 + 14 * half);
        if (!guard(w, 3, m) || !guard(w + 3 + 4 * half, 5, m) || !guard(w + n - 3, 3, m)) continue;
        if (w[-1] < 5 * m || w[n] < 4 * m) continue;
        int ok = 1, k = half == 6;
        for (int i = 0; i < 2 * half && ok; i++) {
            int d = digit(w + 3 + 4 * i + (i < half ? 0 : 5), m, i < half && half == 6 ? 2 : 1);
            ok = d >= 0;
            if (i < half) forms = forms << 1 | (d >= 10);
            t[k++] = (char)('0' + d % 10);
        }
        if (!ok) continue;
        t[k] = 0;
        if (half == 6) {
            int first = 0;
            while (first < 10 && ean13_forms[first] != forms) first++;
            if (first == 10) continue;
            t[0] = (char)('0' + first);
        }
        if (check_digit(t, k - 1) != t[k - 1] - '0') continue;
        f->kind = half == 4 ? CODE_EAN8 : t[0] == '0' ? CODE_UPCA : CODE_EAN13;
        strcpy(f->text, t + (f->kind == CODE_UPCA));
        return n;
    }
    /* UPC-E: 3 + 6 x 4 + 6 widths, 51 modules. The digits' forms tell the first digit and the last. */
    if (left <= 33) return 0;
    float m = 0;
    for (int i = 0; i < 33; i++) m += w[i];
    m /= 51;
    if (!guard(w, 3, m) || !guard(w + 27, 6, m) || w[-1] < 7 * m || w[33] < 6 * m) return 0;
    int forms = 0, check = 0, d[6];
    for (int i = 0; i < 6; i++) {
        if ((d[i] = digit(w + 3 + 4 * i, m, 2)) < 0) return 0;
        forms = forms << 1 | (d[i] >= 10);
        d[i] %= 10;
    }
    int system = !(forms & 0x20);
    if (system) forms ^= 0x3f;
    while (check < 10 && upce_forms[check] != forms) check++;
    if (check == 10) return 0;
    /* the whole number, for its check digit: the last of the six says where the zeros were */
    char t[12] = "00000000000";
    t[0] = (char)('0' + system);
    int lead = d[5] < 3 ? 2 : d[5] == 3 ? 3 : d[5] == 4 ? 4 : 5;
    for (int i = 0; i < lead; i++) t[1 + i] = (char)('0' + d[i]);
    for (int i = lead; i < 5; i++) t[11 - 5 + i] = (char)('0' + d[i]);
    if (d[5] < 3) t[3] = (char)('0' + d[5]);
    else if (d[5] > 4) t[10] = (char)('0' + d[5]);
    if (check_digit(t, 11) != check) return 0;
    f->kind = CODE_UPCE;
    for (int i = 0; i < 6; i++) f->text[1 + i] = (char)('0' + d[i]);
    f->text[0] = t[0];
    f->text[7] = (char)('0' + check);
    f->text[8] = 0;
    return 33;
}

/* ------------------------------------------------------------------ Code 128 */

/* six widths each, 11 modules; 103, 104 and 105 start a code, 106 and a bar of 2 more end it */
static const char c128[107][7] = {
    "212222", "222122", "222221", "121223", "121322", "131222", "122213", "122312", "132212", "221213",
    "221312", "231212", "112232", "122132", "122231", "113222", "123122", "123221", "223211", "221132",
    "221231", "213212", "223112", "312131", "311222", "321122", "321221", "312212", "322112", "322211",
    "212123", "212321", "232121", "111323", "131123", "131321", "112313", "132113", "132311", "211313",
    "231113", "231311", "112133", "112331", "132131", "113123", "113321", "133121", "313121", "211331",
    "231131", "213113", "213311", "213131", "311123", "311321", "331121", "312113", "312311", "332111",
    "314111", "221411", "431111", "111224", "111422", "121124", "121421", "141122", "141221", "112214",
    "112412", "122114", "122411", "142112", "142211", "241211", "221114", "413111", "241112", "134111",
    "111242", "121142", "121241", "114212", "124112", "124211", "411212", "421112", "421211", "212141",
    "214121", "412121", "111143", "111341", "131141", "114113", "114311", "411113", "411311", "113141",
    "114131", "311141", "411131", "211412", "211214", "211232",
    "233111",
};

static int symbol(const float *w, float m)
{
    float sum = 0, best = 2.2f;
    int s = -1;
    for (int i = 0; i < 6; i++) sum += w[i];
    if (!near(sum, 11 * m, 2 * m)) return -1;
    for (int k = 0; k < 107; k++) {
        float off = 0;
        for (int i = 0; i < 6 && off < best; i++) off += fabsf(w[i] * 11 / sum - (float)(c128[k][i] - '0'));
        if (off < best) { best = off; s = k; }
    }
    return s;
}

static int read_128(const float *w, int left, found *f)
{
    float m = (w[0] + w[1] + w[2] + w[3] + w[4] + w[5]) / 11;
    int s = symbol(w, m), n = 0, before = 0, at = 6, shift = 0, last = 0;
    if (s < 103 || s == 106 || w[-1] < 5 * m) return 0;
    int set = s - 103, sum = s;         /* sets A, B, C */
    for (int i = 1; at + 7 < left; i++, at += 6) {
        s = symbol(w + at, m);
        if (s == 106) {
            if (i < 3 || (sum - last * (i - 1)) % 103 != last || !before || !near(w[at + 6], 2 * m, m)
                || w[at + 7] < 5 * m) return 0;
            f->kind = CODE_128;
            f->text[before] = 0;                        /* the last symbol was the check */
            return at + 7;
        }
        if (s < 0 || s >= 103 || n + 4 > TEXT) return 0;
        sum += s * i;
        last = s;
        before = n;
        int now = shift ? !set : set;
        shift = 0;
        if (now == 2 && s < 100) {
            f->text[n++] = (char)('0' + s / 10);
            f->text[n++] = (char)('0' + s % 10);
        } else if (s < 96) {
            int ch = now == 1 || s < 64 ? s + 32 : s - 64;
            if (ch) f->text[n++] = (char)ch;
        } else if (s == 98 && now != 2) shift = 1;
        else if (s == 99) set = 2;
        else if (s == 100 && now != 1) set = 1;
        else if (s == 101 && now != 0) set = 0;         /* else a function's: nothing to show */
    }
    return 0;
}

/* ------------------------------------------------------------------ Code 39 */

static const char c39[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-. $/+%*";
/* which of the nine widths are wide, the first the highest bit */
static const short c39_wide[44] = {
    0x034, 0x121, 0x061, 0x160, 0x031, 0x130, 0x070, 0x025, 0x124, 0x064, 0x109, 0x049, 0x148, 0x019, 0x118,
    0x058, 0x00d, 0x10c, 0x04c, 0x01c, 0x103, 0x043, 0x142, 0x013, 0x112, 0x052, 0x007, 0x106, 0x046, 0x016,
    0x181, 0x0c1, 0x1c0, 0x091, 0x190, 0x0d0, 0x085, 0x184, 0x0c4, 0x0a8, 0x0a2, 0x08a, 0x02a, 0x094,
};

static int letter(const float *w, float *narrow)
{
    /* three of the nine are wide: the widest three, if they stand out */
    int wide = 0;
    float lo = 0, least = 1e9f, most = 0;
    for (int k = 0; k < 3; k++) {
        int at = -1;
        for (int i = 0; i < 9; i++)
            if (!(wide >> (8 - i) & 1) && (at < 0 || w[i] > w[at])) at = i;
        wide |= 1 << (8 - at);
        least = w[at];
    }
    for (int i = 0; i < 9; i++)
        if (!(wide >> (8 - i) & 1)) { lo += w[i] / 6; most = fmaxf(most, w[i]); }
    if (least < 1.35f * most || least < 1.6f * lo || most > 2 * lo) return -1;
    *narrow = lo;
    for (int i = 0; i < 44; i++)
        if (c39_wide[i] == wide) return c39[i];
    return -1;
}

static int read_39(const float *w, int left, found *f)
{
    float m, own;
    if (letter(w, &m) != '*' || w[-1] < 6 * m) return 0;
    int n = 0;
    for (int at = 10; at + 9 < left; at += 10) {
        int ch = letter(w + at, &own);
        if (ch < 0 || !near(own, m, 0.4f * m) || w[at - 1] > 4 * m) return 0;
        if (ch == '*') {
            if (n < 2 || w[at + 9] < 6 * m) return 0;
            f->kind = CODE_39;
            f->text[n] = 0;
            return at + 9;
        }
        if (n + 1 == TEXT) return 0;
        f->text[n++] = (char)ch;
    }
    return 0;
}

/* ------------------------------------------------------------------ a line */

/* The widths along the n values in p; those at the ends are what is there of them. First its tops
   and bottoms, each `least` off the one before or more. The edge between two is where p passes the
   middle of the brightest and the darkest near there: a narrow bar, blurred, is not as dark as a
   wide one, but its edges are where theirs are. */
static void measure(const float *p, int n, float least, widths *o)
{
    int lo = 0, hi = 0, way = 0, turns = 0, edges = 1;      /* way: 1 towards a top, -1 towards a bottom */
    int *at = o->turn;
    for (int i = 1; i <= n; i++) {
        if (i < n && p[i] > p[hi]) hi = i;
        if (i < n && p[i] < p[lo]) lo = i;
        int turn = way >= 0 && (i == n ? way > 0 : p[i] < p[hi] - least) ? hi
                 : way <= 0 && (i == n ? way < 0 : p[i] > p[lo] + least) ? lo : -1;
        if (turn < 0) continue;
        if (way == 0) o->dark = turn == lo;
        if (turns < MAX_LINE) at[turns++] = turn;
        way = turn == hi ? -1 : 1;
        lo = hi = i < n ? i : n - 1;
    }
    o->n = 0;
    o->at[0] = 0;
    for (int i = 0; i + 1 < turns; i++) {
        float a = p[at[i]], b = p[at[i + 1]], top = fmaxf(a, b), low = fminf(a, b), d = (top - low) / 5;
        float most = top, dim = low;
        for (int k = i < 4 ? 0 : i - 4; k < turns && k <= i + 5; k++) {
            most = fmaxf(most, p[at[k]]);
            dim = fminf(dim, p[at[k]]);
        }
        float half = fmaxf(low + d, fminf(top - d, (most + dim) / 2));
        int k = at[i] + 1;
        while (k < at[i + 1] && (p[k] < half) == (a < half)) k++;
        o->at[edges++] = (float)k - (p[k] - half) / (p[k] - p[k - 1]);
    }
    o->at[edges++] = (float)n;
    for (int i = 0; i + 1 < edges; i++) o->w[o->n++] = o->at[i + 1] - o->at[i];
}

static int read_widths(const widths *o, int from, found *f)
{
    int left = o->n - from, n = read_ean(o->w + from, left, f);
    if (!n) n = read_128(o->w + from, left, f);
    if (!n) n = read_39(o->w + from, left, f);
    f->from = from;
    f->to = from + n;
    return n;
}

typedef struct { int kind, lines, way; spot at[4]; char text[TEXT]; } seen;
enum { MAX_SEEN = 16 };

static void note(seen *s, int *n, const found *f, spot a, spot b, int way)
{
    int i = 0;
    while (i < *n && (s[i].kind != f->kind || strcmp(s[i].text, f->text))) i++;
    if (i == MAX_SEEN) return;
    if (i == *n) {
        s[(*n)++] = (seen){ f->kind, 0, way, { a, b, b, a }, "" };
        strcpy(s[i].text, f->text);
    }
    s[i].lines++;
    if (s[i].way == way) { s[i].at[2] = b; s[i].at[3] = a; }    /* only lines the same way round */
}

/* whether the boxes around two codes overlap */
static int overlap(const spot *a, const spot *b)
{
    for (int way = 0; way < 2; way++) {
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
        for (int i = 0; i < 8; i++) {
            const spot *p = i < 4 ? &a[i] : &b[i - 4];
            lo[i / 4] = fminf(lo[i / 4], way ? p->y : p->x);
            hi[i / 4] = fmaxf(hi[i / 4], way ? p->y : p->x);
        }
        if (lo[0] > hi[1] || lo[1] > hi[0]) return 0;
    }
    return 1;
}

int bars_find(const uint8_t *gray, int w, int h, code *out, int max)
{
    static const float ways[8][2] = {
        { 1, 0 }, { 0, 1 }, { 0.7071f, 0.7071f }, { 0.7071f, -0.7071f },
        { 0.9239f, 0.3827f }, { 0.9239f, -0.3827f }, { 0.3827f, 0.9239f }, { 0.3827f, -0.9239f },
    };
    struct { float p[MAX_LINE]; widths o, back; } *t = malloc(sizeof *t);
    seen s[MAX_SEEN];
    int ns = 0, n = 0;
    if (!t) return 0;
    int apart = (w < h ? w : h) / 64;
    if (apart < 3) apart = 3;
    for (int way = 0; way < 8; way++) {
        float dx = ways[way][0], dy = ways[way][1], cx = (float)w / 2, cy = (float)h / 2;
        float far = hypotf(cx, cy);
        for (float off = -far; off < far; off += (float)apart) {
            /* the line's part inside the picture, a pixel in */
            float x0 = cx - dy * off, y0 = cy + dx * off, from = -far, to = far;
            if (fabsf(dx) > 0.1f) { from = fmaxf(from, (2 - x0) / dx); to = fminf(to, ((float)w - 3 - x0) / dx); }
            else if (x0 < 2 || x0 > (float)w - 3) continue;
            if (fabsf(dy) > 0.1f) {
                float a = (2 - y0) / dy, b = ((float)h - 3 - y0) / dy;
                from = fmaxf(from, fminf(a, b));
                to = fminf(to, fmaxf(a, b));
            } else if (y0 < 2 || y0 > (float)h - 3) continue;
            int len = (int)(to - from);
            if (len < 60) continue;
            if (len > MAX_LINE) len = MAX_LINE;
            float lo = 255, hi = 0;
            for (int i = 0; i < len; i++) {
                /* between pixels when the line is not along them, and with the two beside it */
                float x = x0 + (from + (float)i) * dx, y = y0 + (from + (float)i) * dy;
                int ix = (int)x, iy = (int)y;
                const uint8_t *q = gray + (size_t)iy * w + ix;
                float fx = x - (float)ix, fy = y - (float)iy, v;
                if (way == 0) v = (float)(q[-w] + q[0] + q[w]) / 3;
                else if (way == 1) v = (float)(q[-1] + q[0] + q[1]) / 3;
                else v = (1 - fy) * ((1 - fx) * q[0] + fx * q[1]) + fy * ((1 - fx) * q[w] + fx * q[w + 1]);
                t->p[i] = v;
                lo = fminf(lo, v);
                hi = fmaxf(hi, v);
            }
            if (hi - lo < 30) continue;
            measure(t->p, len, fmaxf(8, (hi - lo) * 0.12f), &t->o);
            widths *o = &t->o, *r = &t->back;
            if (o->n < 25) continue;
            r->n = o->n;
            r->dark = o->dark ^ !(o->n & 1);
            for (int i = 0; i < o->n; i++) r->w[i] = o->w[o->n - 1 - i];
            for (int back = 0; back < 2; back++) {
                const widths *u = back ? r : o;
                for (int i = u->dark ? 2 : 1; i + 25 <= u->n; i += 2) {
                    found f;
                    if (!read_widths(u, i, &f)) continue;
                    float a = o->at[back ? o->n - f.from : f.from] + from, b = o->at[back ? o->n - f.to : f.to] + from;
                    note(s, &ns, &f, (spot){ x0 + a * dx, y0 + a * dy }, (spot){ x0 + b * dx, y0 + b * dy }, way);
                    i = f.to - 1;
                }
            }
        }
    }
    free(t);
    /* One line may misread; those with the weaker checks need more that agree. And a line that comes
       in by the ends of the bars sees a part of a code, which can look like a whole one. */
    for (int i = 0; i < ns && n < max; i++) {
        int part = 0;
        for (int k = 0; k < ns; k++) part |= s[k].lines > 2 * s[i].lines && overlap(s[i].at, s[k].at);
        if (part || s[i].lines < (s[i].kind == CODE_39 || s[i].kind == CODE_UPCE || s[i].kind == CODE_EAN8 ? 3 : 2)) continue;
        out[n].kind = s[i].kind;
        memcpy(out[n].at, s[i].at, sizeof out[n].at);
        strcpy(out[n++].text, s[i].text);
    }
    return n;
}
