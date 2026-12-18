/* capk QR codes: text into a QR code (ISO/IEC 18004, model 2), and the canvas. The smallest of the
 * 40 sizes that holds the text, with as much error correction as still fits in it.
 * apps/scan, which reads them, uses the capk__qr_ functions here too, so that both sides have the
 * same tables. Nothing here keeps state: any thread may call it. */
#include "capk.h"
#include <string.h>

/* by level (L M Q H) and version: the error correction bytes in each block, and the blocks */
static const uint8_t ecc_bytes[4][40] = {
    { 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28,
      28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 },
    { 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26,
      26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28 },
    { 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30,
      28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 },
    { 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28,
      30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30 },
};
static const uint8_t ecc_blocks[4][40] = {
    { 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8,
      8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25 },
    { 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16,
      17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49 },
    { 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20,
      23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68 },
    { 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25,
      25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81 },
};

capk__qr_plan capk__qr_layout(int version, int level)
{
    int v = version, bits = (16 * v + 128) * v + 64;       /* all modules but the fixed ones */
    if (v >= 2) {
        int n = v / 7 + 2;
        bits -= (25 * n - 10) * n - 55;
    }
    if (v >= 7) bits -= 36;
    return (capk__qr_plan){ bits / 8, ecc_blocks[level][v - 1], ecc_bytes[level][v - 1] };
}

/* ------------------------------------------------------------------ the grid */

static void set(uint8_t *m, int size, int x, int y, int dark)
{
    m[y * size + x] = (uint8_t)(CAPK__QR_FIXED | (dark != 0));
}

/* rings around cx, cy out to radius r, the one at `light` light; what is off the grid is cut */
static void rings(uint8_t *m, int size, int cx, int cy, int r, int light)
{
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++) {
            int x = cx + dx, y = cy + dy, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
            int d = ax > ay ? ax : ay;
            if (x >= 0 && y >= 0 && x < size && y < size) set(m, size, x, y, d != light && d != 4);
        }
}

void capk__qr_frame(uint8_t *m, int version)
{
    int size = 17 + 4 * version;
    memset(m, 0, (size_t)size * size);
    for (int i = 0; i < size; i++) {
        set(m, size, 6, i, i % 2 == 0);
        set(m, size, i, 6, i % 2 == 0);
    }
    rings(m, size, 3, 3, 4, 2);
    rings(m, size, size - 4, 3, 4, 2);
    rings(m, size, 3, size - 4, 4, 2);
    if (version >= 2) {
        int n = version / 7 + 2, at[7] = { 6 };
        int step = (version * 8 + n * 3 + 5) / (n * 4 - 4) * 2;
        for (int i = n - 1, p = size - 7; i > 0; i--, p -= step) at[i] = p;
        for (int i = 0; i < n; i++)
            for (int k = 0; k < n; k++)
                if (!((i == 0 && k == 0) || (i == 0 && k == n - 1) || (i == n - 1 && k == 0)))
                    rings(m, size, at[i], at[k], 2, 1);
    }
    capk__qr_format(m, size, 0);                /* keeps its place */
    if (version < 7) return;
    unsigned rem = (unsigned)version;
    for (int i = 0; i < 12; i++) rem = rem << 1 ^ (rem >> 11) * 0x1f25;
    unsigned bits = (unsigned)version << 12 | rem;
    for (int i = 0; i < 18; i++) {
        set(m, size, size - 11 + i % 3, i / 3, bits >> i & 1);
        set(m, size, i / 3, size - 11 + i % 3, bits >> i & 1);
    }
}

unsigned capk__qr_format_bits(int level, int mask)
{
    unsigned data = (unsigned)((level ^ 1) << 3 | mask), rem = data;    /* L M Q H are 1 0 3 2 */
    for (int i = 0; i < 10; i++) rem = rem << 1 ^ (rem >> 9) * 0x537;
    return (data << 10 | rem) ^ 0x5412;
}

void capk__qr_format_at(int size, int copy, int i, int *x, int *y)
{
    if (copy == 0) {
        *x = i < 8 ? 8 : i == 8 ? 7 : 14 - i;
        *y = i < 6 ? i : i < 8 ? i + 1 : 8;
    } else {
        *x = i < 8 ? size - 1 - i : 8;
        *y = i < 8 ? 8 : size - 15 + i;
    }
}

void capk__qr_format(uint8_t *m, int size, unsigned bits)
{
    for (int copy = 0; copy < 2; copy++)
        for (int i = 0; i < 15; i++) {
            int x, y;
            capk__qr_format_at(size, copy, i, &x, &y);
            set(m, size, x, y, bits >> i & 1);
        }
    set(m, size, 8, size - 8, 1);
}

int capk__qr_mask(int mask, int x, int y)
{
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

int capk__qr_next(const uint8_t *m, int size, int *at)
{
    /* up and down in columns two wide, from the right; the timing column, 6, is in none */
    while (*at < 2 * size * ((size - 1) / 2)) {
        int i = (*at)++, pair = i / (2 * size), row = i / 2 % size;
        int right = size - 1 - 2 * pair;
        if (right <= 6) right--;
        int k = (pair % 2 ? row : size - 1 - row) * size + right - i % 2;
        if (!(m[k] & CAPK__QR_FIXED)) return k;
    }
    return -1;
}

/* ------------------------------------------------------------------ the text */

static const char alnum[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
enum { NUMERIC, ALNUM, BYTES };

typedef struct { uint8_t *d; int n; } bits;
static void put(bits *b, unsigned v, int n)
{
    for (int i = n - 1; i >= 0; i--, b->n++)
        if (v >> i & 1) b->d[b->n / 8] |= (uint8_t)(0x80 >> b->n % 8);
}

static int kind_of(const char *s, int n)
{
    int kind = NUMERIC;
    for (int i = 0; i < n; i++)
        if (s[i] < '0' || s[i] > '9') {
            if (!strchr(alnum, s[i])) return BYTES;
            kind = ALNUM;
        }
    return kind;
}

/* how many bits the count of characters takes */
static int count_bits(int kind, int version)
{
    static const uint8_t n[3][3] = { { 10, 12, 14 }, { 9, 11, 13 }, { 8, 16, 16 } };
    return n[kind][version < 10 ? 0 : version < 27 ? 1 : 2];
}

static void put_text(bits *b, int kind, int version, const char *s, int n)
{
    put(b, 1u << kind, 4);
    put(b, (unsigned)n, count_bits(kind, version));
    if (kind == BYTES) {
        for (int i = 0; i < n; i++) put(b, (uint8_t)s[i], 8);
    } else if (kind == ALNUM) {
        for (int i = 0; i < n; i += 2) {
            unsigned v = (unsigned)(strchr(alnum, s[i]) - alnum);
            if (i + 1 < n) put(b, v * 45 + (unsigned)(strchr(alnum, s[i + 1]) - alnum), 11);
            else put(b, v, 6);
        }
    } else {
        for (int i = 0; i < n; i += 3) {
            unsigned v = 0;
            int k = n - i < 3 ? n - i : 3;
            for (int j = 0; j < k; j++) v = v * 10 + (unsigned)(s[i + j] - '0');
            put(b, v, 3 * k + 1);
        }
    }
}

/* ------------------------------------------------------------------ error correction */

static uint8_t mul(uint8_t a, uint8_t b)        /* in GF(256), modulo x^8 + x^4 + x^3 + x^2 + 1 */
{
    unsigned r = 0;
    for (int i = 7; i >= 0; i--) {
        r = r << 1 ^ (r >> 7) * 0x11d;
        if (b >> i & 1) r ^= a;
    }
    return (uint8_t)r;
}

/* the data in d into all the words of the code: its blocks with their Reed-Solomon remainders,
   taken in turn */
static void add_ecc(const uint8_t *d, capk__qr_plan p, uint8_t *words)
{
    int shorter = p.blocks - p.words % p.blocks, len = p.words / p.blocks - p.ecc;
    int data = p.words - p.blocks * p.ecc;
    uint8_t gen[30] = {0}, root = 1;
    gen[p.ecc - 1] = 1;
    for (int i = 0; i < p.ecc; i++, root = mul(root, 2))
        for (int j = 0; j < p.ecc; j++) {
            gen[j] = mul(gen[j], root);
            if (j + 1 < p.ecc) gen[j] ^= gen[j + 1];
        }
    for (int b = 0; b < p.blocks; b++) {
        int n = len + (b >= shorter);
        uint8_t rem[30] = {0};
        for (int i = 0; i < n; i++) {
            uint8_t f = d[i] ^ rem[0];
            memmove(rem, rem + 1, 29);
            rem[p.ecc - 1] = 0;
            for (int j = 0; j < p.ecc; j++) rem[j] ^= mul(gen[j], f);
            words[i < len ? i * p.blocks + b : len * p.blocks + b - shorter] = d[i];
        }
        for (int i = 0; i < p.ecc; i++) words[data + i * p.blocks + b] = rem[i];
        d += n;
    }
}

/* ------------------------------------------------------------------ the mask */

/* how hard m is to read, by the standard's four rules: the lower the better */
static int penalty(const uint8_t *m, int size)
{
    int score = 0, total = 0;
    for (int way = 0; way < 2; way++)           /* rows, then columns */
        for (int i = 0; i < size; i++) {
            int run = 0, was = -1;
            unsigned last = 0;                  /* the last 11 modules */
            for (int k = 0; k < size; k++) {
                int v = (way ? m[k * size + i] : m[i * size + k]) & 1;
                run = v == was ? run + 1 : 1;
                was = v;
                score += run == 5 ? 3 : run > 5;
                last = (last << 1 | (unsigned)v) & 0x7ff;
                if (k >= 10 && (last == 0x5d0 || last == 0x05d)) score += 40;   /* like a finder */
                if (!way) total += v;
            }
        }
    for (int y = 0; y + 1 < size; y++)
        for (int x = 0; x + 1 < size; x++) {
            const uint8_t *p = m + y * size + x;
            if (!(((p[0] ^ p[1]) | (p[0] ^ p[size]) | (p[0] ^ p[size + 1])) & 1)) score += 3;
        }
    int off = 20 * total - 10 * size * size;    /* each 5% away from half dark */
    return score + (off < 0 ? -off : off) / (size * size) * 10;
}

int capk_qr_make(capk_qr *q, const char *text)
{
    size_t len = strlen(text);
    q->size = 0;
    if (len > 7089) return -1;
    int n = (int)len, kind = kind_of(text, n), version, level = 0, need = 0;
    for (version = 1; version <= 40; version++) {
        int body = kind == BYTES ? 8 * n : kind == ALNUM ? n / 2 * 11 + n % 2 * 6
                                                         : n / 3 * 10 + (n % 3 ? n % 3 * 3 + 1 : 0);
        need = 4 + count_bits(kind, version) + body;
        capk__qr_plan p = capk__qr_layout(version, 0);
        if (need <= 8 * (p.words - p.blocks * p.ecc)) break;
    }
    if (version > 40) return -1;
    capk__qr_plan p = capk__qr_layout(version, 0);
    for (int l = 1; l < 4; l++) {
        capk__qr_plan t = capk__qr_layout(version, l);
        if (need <= 8 * (t.words - t.blocks * t.ecc)) { p = t; level = l; }
    }

    uint8_t data[CAPK__QR_WORDS] = {0}, words[CAPK__QR_WORDS];
    bits b = { data, 0 };
    put_text(&b, kind, version, text, n);       /* then up to 4 zeros, which are there already */
    int room = p.words - p.blocks * p.ecc;
    for (int i = (b.n + 4 + 7) / 8, k = 0; i < room; i++, k++) data[i] = k % 2 ? 0x11 : 0xec;
    add_ecc(data, p, words);

    q->size = 17 + 4 * version;
    capk__qr_frame(q->m, version);
    for (int at = 0, i = 0, k; (k = capk__qr_next(q->m, q->size, &at)) >= 0; i++)
        q->m[k] = i < 8 * p.words ? words[i / 8] >> (7 - i % 8) & 1 : 0;
    int best = 0, least = 0;
    for (int mask = 0; mask <= 8; mask++) {     /* each tried and taken off again, then the best */
        int use = mask < 8 ? mask : best;
        capk__qr_format(q->m, q->size, capk__qr_format_bits(level, use));
        for (int pass = 0; pass < 2; pass++) {
            for (int y = 0; y < q->size; y++)
                for (int x = 0; x < q->size; x++) {
                    uint8_t *m = &q->m[y * q->size + x];
                    if (!(*m & CAPK__QR_FIXED)) *m ^= (uint8_t)capk__qr_mask(use, x, y);
                }
            if (mask == 8) break;
            if (pass) continue;
            int bad = penalty(q->m, q->size);
            if (!mask || bad < least) { least = bad; best = mask; }
        }
    }
    for (int i = 0; i < q->size * q->size; i++) q->m[i] &= 1;
    return 0;
}

capk_box capk_qr_draw(capk_canvas *c, const capk_qr *q, capk_box b)
{
    int n = q->size + 8, side = b.w < b.h ? b.w : b.h, s = side / n;
    if (!q->size || s < 1) return (capk_box){ b.x, b.y, 0, 0 };
    capk_box r = { b.x + (b.w - n * s) / 2, b.y + (b.h - n * s) / 2, n * s, n * s };
    capk_rect(c, r.x, r.y, r.w, r.h, RGB(255, 255, 255));
    for (int y = 0; y < q->size; y++)
        for (int x = 0, from; x < q->size; x++) {
            if (!q->m[y * q->size + x]) continue;
            for (from = x; x < q->size && q->m[y * q->size + x]; x++) {}
            capk_rect(c, r.x + (4 + from) * s, r.y + (4 + y) * s, (x - from) * s, s, RGB(0, 0, 0));
        }
    return r;
}
