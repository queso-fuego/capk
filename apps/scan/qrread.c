/* From a QR code's modules to its text: the format, the mask, error correction, the segments.
 * Where the modules are is in runtime/qr.c, which makes them. */
#include "codes.h"
#include <string.h>

/* ------------------------------------------------------------------ Reed-Solomon, in GF(256) */

typedef struct { uint8_t exp[510], log[256]; } field;

static void make_field(field *f)
{
    unsigned x = 1;
    for (int i = 0; i < 255; i++) {
        f->exp[i] = f->exp[i + 255] = (uint8_t)x;
        f->log[x] = (uint8_t)i;
        x = x << 1 ^ (x >> 7) * 0x11d;
    }
}

static uint8_t mul(const field *f, uint8_t a, uint8_t b)
{
    return a && b ? f->exp[f->log[a] + f->log[b]] : 0;
}
static uint8_t over(const field *f, uint8_t a, uint8_t b)
{
    return a ? f->exp[f->log[a] + 255 - f->log[b]] : 0;
}

/* what is wrong with the n words in d, the last ecc of them for correction: 1 if nothing is */
static int syndromes(const field *f, const uint8_t *d, int n, int ecc, uint8_t *s)
{
    int bad = 0;
    for (int i = 0; i < ecc; i++) {
        s[i] = 0;
        for (int k = 0; k < n; k++) s[i] = mul(f, s[i], f->exp[i]) ^ d[k];
        bad |= s[i];
    }
    return !bad;
}

static int correct(const field *f, uint8_t *d, int n, int ecc)      /* 0, or -1: too many are wrong */
{
    uint8_t s[30], loc[31] = { 1 }, was[31] = { 1 }, b = 1;
    if (syndromes(f, d, n, ecc, s)) return 0;
    int len = 0;
    for (int i = 0, m = 1; i < ecc; i++, m++) {         /* Berlekamp-Massey: the error locator */
        uint8_t t[31], e = s[i];
        for (int k = 1; k <= len; k++) e ^= mul(f, loc[k], s[i - k]);
        if (!e) continue;
        memcpy(t, loc, sizeof t);
        uint8_t q = over(f, e, b);
        for (int k = 0; k + m <= 30; k++) loc[k + m] ^= mul(f, q, was[k]);
        if (2 * len > i) continue;
        len = i + 1 - len;
        memcpy(was, t, sizeof was);
        b = e;
        m = 0;
    }
    if (2 * len > ecc) return -1;
    uint8_t val[30] = {0};                              /* the error evaluator */
    for (int i = 0; i < ecc; i++)
        for (int k = 0; k <= len && k <= i; k++) val[i] ^= mul(f, loc[k], s[i - k]);
    for (int at = 0; at < n; at++) {                    /* its roots say where, Forney how much */
        int inv = (255 - (n - 1 - at)) % 255;
        uint8_t sum = 0, odd = 0, v = 0;
        for (int k = 0; k <= len; k++) {
            uint8_t t = mul(f, loc[k], f->exp[inv * k % 255]);
            sum ^= t;
            if (k & 1) odd ^= t;
        }
        if (sum) continue;
        if (!odd) return -1;
        for (int k = 0; k < ecc; k++) v ^= mul(f, val[k], f->exp[inv * k % 255]);
        d[at] ^= over(f, v, odd);
    }
    return syndromes(f, d, n, ecc, s) ? 0 : -1;
}

/* ------------------------------------------------------------------ the text */

typedef struct { const uint8_t *d; int at, end; } bits;

static unsigned get(bits *b, int n)
{
    unsigned v = 0;
    while (n--) {
        v = v << 1 | (b->at < b->end ? b->d[b->at / 8] >> (7 - b->at % 8) & 1u : 0);
        b->at++;
    }
    return v;
}

static const char alnum[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
static const char unknown[] = "\xef\xbf\xbd";           /* U+FFFD */

/* the bytes of all segments: how many, or -1 if it makes no sense. Japanese in its own mode comes
   out as U+FFFD: it would need a table of 7000 characters. */
static int segments(bits *b, int version, char *raw, int room)
{
    static const uint8_t count[4][3] = { { 10, 12, 14 }, { 9, 11, 13 }, { 8, 16, 16 }, { 8, 10, 12 } };
    int n = 0, size = version < 10 ? 0 : version < 27 ? 1 : 2;
    while (b->at + 4 <= b->end) {
        unsigned mode = get(b, 4);
        if (mode == 0) break;
        if (mode == 3) { get(b, 16); continue; }        /* one of several codes */
        if (mode == 5) continue;                        /* GS1 */
        if (mode == 9) { get(b, 8); continue; }
        if (mode == 7) {                                /* which character set: worked out instead */
            unsigned v = get(b, 8);
            get(b, v < 0x80 ? 0 : v < 0xc0 ? 8 : 16);
            continue;
        }
        int kind = mode == 1 ? 0 : mode == 2 ? 1 : mode == 4 ? 2 : mode == 8 ? 3 : -1;
        if (kind < 0) return -1;
        int left = (int)get(b, count[kind][size]);
        if (n + left * (kind == 3 ? 3 : 1) > room) return -1;
        while (left > 0) {
            if (kind == 0) {
                int k = left < 3 ? left : 3;
                unsigned v = get(b, 3 * k + 1);
                if (v >= (k == 3 ? 1000u : k == 2 ? 100u : 10u)) return -1;
                for (int i = k - 1; i >= 0; i--, v /= 10) raw[n + i] = (char)('0' + v % 10);
                n += k;
                left -= k;
            } else if (kind == 1) {
                unsigned v = get(b, left > 1 ? 11 : 6);
                if (v >= (left > 1 ? 45u * 45u : 45u)) return -1;
                if (left > 1) raw[n++] = alnum[v / 45];
                raw[n++] = alnum[v % 45];
                left -= 2;
            } else if (kind == 2) {
                raw[n++] = (char)get(b, 8);
                left--;
            } else {
                get(b, 13);
                memcpy(raw + n, unknown, 3);
                n += 3;
                left--;
            }
        }
        if (b->at > b->end) return -1;
    }
    return n;
}

/* raw, which ends with a 0, as UTF-8: what it is nearly always. What is not must be Latin-1, the standard's default. */
static int to_text(const char *raw, int n, char *text)
{
    int utf8 = 1, len = 0;
    for (const char *s = raw; s < raw + n;) {
        const char *was = s;
        if (*s ? capk_utf8_next(&s) == 0xfffd && memcmp(was, unknown, 3) : (s++, 0)) { utf8 = 0; break; }
    }
    for (int i = 0; i < n && len + 4 <= CODE_TEXT; i++) {
        if (!raw[i]) { memcpy(text + len, unknown, 3); len += 3; }
        else if (utf8) text[len++] = raw[i];
        else len += capk_utf8_put(text + len, (uint8_t)raw[i]);
    }
    text[len] = 0;
    return len;
}

int qr_read(const uint8_t *grid, int size, char text[CODE_TEXT])
{
    int version = (size - 17) / 4, best = 99, level = 0, mask = 0;
    if (version < 1 || version > 40 || size != 17 + 4 * version) return -1;
    for (int copy = 0; copy < 2; copy++) {
        unsigned got = 0;
        for (int i = 0, x, y; i < 15; i++) {
            capk__qr_format_at(size, copy, i, &x, &y);
            got |= (unsigned)grid[y * size + x] << i;
        }
        for (int f = 0; f < 32; f++) {
            unsigned off = got ^ capk__qr_format_bits(f >> 3, f & 7);
            int n = 0;
            for (; off; off &= off - 1) n++;
            if (n < best) { best = n; level = f >> 3; mask = f & 7; }
        }
    }
    if (best > 3) return -1;

    uint8_t frame[177 * 177], words[CAPK__QR_WORDS] = {0}, data[CAPK__QR_WORDS], block[256];
    capk__qr_plan p = capk__qr_layout(version, level);
    capk__qr_frame(frame, version);
    for (int at = 0, i = 0, k; i < 8 * p.words && (k = capk__qr_next(frame, size, &at)) >= 0; i++)
        if (grid[k] ^ capk__qr_mask(mask, k % size, k / size)) words[i / 8] |= (uint8_t)(0x80 >> i % 8);

    field f;
    make_field(&f);
    int shorter = p.blocks - p.words % p.blocks, len = p.words / p.blocks - p.ecc, n = 0;
    int all = p.words - p.blocks * p.ecc;
    for (int b = 0; b < p.blocks; b++) {
        int own = len + (b >= shorter);
        for (int i = 0; i < own; i++) block[i] = words[i < len ? i * p.blocks + b : len * p.blocks + b - shorter];
        for (int i = 0; i < p.ecc; i++) block[own + i] = words[all + i * p.blocks + b];
        if (correct(&f, block, own + p.ecc, p.ecc)) return -1;
        memcpy(data + n, block, (size_t)own);
        n += own;
    }
    char raw[CODE_TEXT];
    bits b = { data, 0, 8 * n };
    int size_raw = segments(&b, version, raw, 7100);
    if (size_raw < 0) return -1;
    raw[size_raw] = 0;
    return to_text(raw, size_raw, text);
}
