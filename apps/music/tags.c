#include "tags.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MAX_TEXT 4096                   /* bytes of a tag's text that are read */
#define MAX_COVER (16 << 20)
#define MAX_PACKET (24 << 20)           /* an Ogg comment packet, which has the cover inside */

/* the bytes of a file, or of a piece of one that is in memory */
typedef struct { int fd; const uint8_t *mem; int64_t size; } source;

static size_t get(const source *s, int64_t at, void *to, size_t n)      /* how many there were */
{
    if (at < 0 || at >= s->size) return 0;
    if ((int64_t)n > s->size - at) n = (size_t)(s->size - at);
    if (s->mem) { memcpy(to, s->mem + at, n); return n; }
    size_t got = 0;
    for (ssize_t r; got < n; got += (size_t)r)
        if ((r = pread(s->fd, (char *)to + got, n - got, (off_t)(at + (int64_t)got))) <= 0) break;
    return got;
}

static uint8_t *copy(const source *s, int64_t at, size_t n)             /* all n, malloc'd, a 0 after them; or NULL */
{
    if (at < 0 || (int64_t)n > s->size - at) return NULL;
    uint8_t *d = malloc(n + 1);
    if (d && get(s, at, d, n) != n) { free(d); d = NULL; }
    if (d) d[n] = 0;
    return d;
}

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be24(const uint8_t *p) { return (uint32_t)p[0] << 16 | be16(p + 1); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | be24(p + 1); }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static uint32_t le16(const uint8_t *p) { return (uint32_t)p[1] << 8 | p[0]; }
static uint32_t le32(const uint8_t *p) { return le16(p + 2) << 16 | le16(p); }
static uint32_t safe32(const uint8_t *p)            /* ID3's: 7 bits in each byte */
{
    return (uint32_t)(p[0] & 127) << 21 | (uint32_t)(p[1] & 127) << 14 | (uint32_t)(p[2] & 127) << 7 | (p[3] & 127);
}

/* ------------------------------------------------------------------ text */

static size_t put_utf8(char *d, uint32_t c)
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

enum { LATIN1, UTF16, UTF16BE, UTF8 };              /* as ID3 numbers them */

/* text as one line of UTF-8, malloc'd, without spaces around it; NULL if nothing is left. Where
   a tag has several values, with a 0 between them, it is the first. */
static char *text(const uint8_t *p, size_t n, int coding)
{
    if (n > MAX_TEXT) n = MAX_TEXT;
    char *d = malloc(n * 2 + 5), *o = d;
    if (!d) return NULL;
    if (coding == UTF16 || coding == UTF16BE) {
        int little = 0;
        if (n >= 2 && ((p[0] == 0xff && p[1] == 0xfe) || (p[0] == 0xfe && p[1] == 0xff))) { little = p[0] == 0xff; p += 2; n -= 2; }
        for (size_t i = 0; i + 1 < n; i += 2) {
            uint32_t c = little ? le16(p + i) : be16(p + i);
            if (!c) break;
            if (c >= 0xd800 && c < 0xdc00 && i + 3 < n) {
                uint32_t low = little ? le16(p + i + 2) : be16(p + i + 2);
                if (low >= 0xdc00 && low < 0xe000) { c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00); i += 2; }
            }
            if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
            o += put_utf8(o, c);
        }
    } else {
        for (size_t i = 0; i < n && p[i]; i++) {
            if (coding == UTF8) *o++ = (char)p[i];
            else o += put_utf8(o, p[i]);
        }
    }
    *o = 0;
    for (char *c = d; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    while (o > d && o[-1] == ' ') *--o = 0;
    size_t lead = strspn(d, " ");
    memmove(d, d + lead, strlen(d + lead) + 1);
    if (!*d) { free(d); return NULL; }
    return d;
}

static void keep(char **to, char *s)                /* the first one said counts */
{
    if (*to) free(s);
    else *to = s;
}

static int number(const char *s)                    /* "3" or "3/12" */
{
    int n = 0;
    for (; s && *s >= '0' && *s <= '9' && n < 100000; s++) n = n * 10 + *s - '0';
    return n;
}

static void keep_number(int *to, char *s)
{
    if (!*to) *to = number(s);
    free(s);
}

static void keep_cover(tags *t, const source *s, int64_t at, int64_t n)
{
    if (t->cover || n < 8 || n > MAX_COVER) return;
    t->cover = copy(s, at, (size_t)n);
    t->cover_size = t->cover ? (size_t)n : 0;
}

/* ------------------------------------------------------------------ ID3 */

/* one frame, its body at at..at + n of s */
static void id3_frame(const source *s, const char *name, int64_t at, int64_t n, int cover, tags *t)
{
    static const char *const names[6][2] = {
        { "TIT2", "TT2" }, { "TPE1", "TP1" }, { "TALB", "TAL" }, { "TRCK", "TRK" }, { "TPOS", "TPA" }, { "APIC", "PIC" }
    };
    int k = 0;
    while (k < 6 && strcmp(name, names[k][0]) && strcmp(name, names[k][1])) k++;
    if (k == 6 || n < 2) return;
    uint8_t d[MAX_TEXT + 1];
    size_t got = get(s, at, d, n < (int64_t)sizeof d ? (size_t)n : sizeof d);
    if (got < 2 || d[0] > UTF8) return;
    if (k < 5) {
        char *v = text(d + 1, got - 1, d[0]);
        if (!v) return;
        if (k < 3) keep(k == 0 ? &t->title : k == 1 ? &t->artist : &t->album, v);
        else keep_number(k == 3 ? &t->track : &t->disc, v);
        return;
    }
    /* a picture: its type of file, what it shows (a byte), a description, and the file */
    size_t i = 1;
    if (!cover) return;
    if (name[3]) { while (i < got && d[i]) i++; i++; }
    else i += 3;
    i++;
    if (d[0] == UTF16 || d[0] == UTF16BE) { while (i + 1 < got && (d[i] || d[i + 1])) i += 2; i += 2; }
    else { while (i < got && d[i]) i++; i++; }
    if (i < got) keep_cover(t, s, at + (int64_t)i, n - (int64_t)i);
}

static size_t unsync(uint8_t *d, size_t n)          /* ff 00 was written for ff */
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        d[o++] = d[i];
        if (d[i] == 0xff && i + 1 < n && !d[i + 1]) i++;
    }
    return o;
}

/* the ID3v2 tag at at, if there is one: returns where it ends */
static int64_t id3v2(const source *s, int64_t at, int cover, tags *t)
{
    uint8_t h[10];
    if (get(s, at, h, 10) < 10 || memcmp(h, "ID3", 3) || h[3] < 2 || h[3] > 4) return at;
    int version = h[3], head = version == 2 ? 6 : 10;
    int64_t size = safe32(h + 6), end = at + 10 + size + (version == 4 && h[5] & 0x10 ? 10 : 0);
    uint8_t *all = NULL;
    source in = *s;
    int64_t p = at + 10, stop = p + size;
    if (h[5] & 0x80 && version < 4) {               /* all of it unsynchronized: undone in memory */
        if (size > MAX_COVER || !(all = copy(s, p, (size_t)size))) return end;
        in = (source){ -1, all, (int64_t)unsync(all, (size_t)size) };
        p = 0;
        stop = in.size;
    }
    if (h[5] & 0x40 && version > 2 && get(&in, p, h, 4) == 4)       /* an extended header */
        p += version == 4 ? safe32(h) : 4 + (int64_t)be32(h);
    while (p + head < stop && get(&in, p, h, (size_t)head) == (size_t)head && h[0]) {
        char name[5] = { 0 };
        memcpy(name, h, version == 2 ? 3 : 4);
        int64_t n = version == 2 ? be24(h + 3) : version == 3 || (h[4] | h[5] | h[6] | h[7]) & 0x80 ? be32(h + 4) : safe32(h + 4);
        int flags = version == 2 ? 0 : h[9];
        p += head;
        if (n > stop - p) break;
        if (version == 4 && flags & 0x02) {         /* unsynchronized, perhaps after its length */
            int skip = flags & 0x01 ? 4 : 0;
            uint8_t *d = n > skip && n <= MAX_COVER && !(flags & 0x0c) ? copy(&in, p + skip, (size_t)(n - skip)) : NULL;
            if (d) {
                source one = { -1, d, (int64_t)unsync(d, (size_t)(n - skip)) };
                id3_frame(&one, name, 0, one.size, cover, t);
                free(d);
            }
        } else if (!(flags & (version == 4 ? 0x0c : 0xc0))) {       /* not compressed or encrypted */
            int skip = version == 4 && flags & 0x01 ? 4 : 0;
            id3_frame(&in, name, p + skip, n - skip, cover, t);
        }
        p += n;
    }
    free(all);
    return end;
}

static void id3v1(const source *s, tags *t)         /* the last 128 bytes, in fixed places */
{
    uint8_t d[128];
    if (s->size < 128 || get(s, s->size - 128, d, 128) < 128 || memcmp(d, "TAG", 3)) return;
    keep(&t->title, text(d + 3, 30, LATIN1));
    keep(&t->artist, text(d + 33, 30, LATIN1));
    keep(&t->album, text(d + 63, 30, LATIN1));
    if (!t->track && !d[125]) t->track = d[126];
}

/* ------------------------------------------------------------------ MP3 */

typedef struct { int rate, kbps, samples, mono, v1, bytes; } mp3_head;

static int mp3_header(const uint8_t *p, mp3_head *h)
{
    static const short v1[3][15] = {                /* layers 1, 2 and 3 */
        { 0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
        { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 }
    }, v2[2][15] = {                                /* layer 1, and 2 and 3 */
        { 0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
        { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 }
    };
    static const int rates[3] = { 44100, 48000, 32000 };
    int version = p[1] >> 3 & 3, layer = 4 - (p[1] >> 1 & 3), k = p[2] >> 4, r = p[2] >> 2 & 3;
    if (p[0] != 0xff || (p[1] & 0xe0) != 0xe0 || version == 1 || layer == 4 || k == 0 || k == 15 || r == 3) return 0;
    h->v1 = version == 3;
    h->rate = rates[r] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    h->kbps = h->v1 ? v1[layer - 1][k] : v2[layer > 1][k];
    h->samples = layer == 1 ? 384 : layer == 3 && !h->v1 ? 576 : 1152;
    h->mono = p[3] >> 6 == 3;
    int pad = p[2] >> 1 & 1;
    h->bytes = layer == 1 ? (12000 * h->kbps / h->rate + pad) * 4 : h->samples / 8 * 1000 * h->kbps / h->rate + pad;
    return 1;
}

/* the first frame at or after at: how long the file is. 0, or -1 if there is none. */
static int mp3(const source *s, int64_t at, tags *t)
{
    uint8_t d[4096 + 4];
    mp3_head h = { 0 }, next;
    int64_t from = at, found = -1;
    for (; from < at + (1 << 17) && found < 0; from += 4096) {
        size_t n = get(s, from, d, sizeof d);
        if (n < 4) break;
        for (size_t i = 0; i + 4 <= n && i < 4096 && found < 0; i++) {
            uint8_t e[4];
            if (!mp3_header(d + i, &h)) continue;
            /* two in a row, or it is something else that looks like one */
            int64_t then = from + (int64_t)i + h.bytes;
            if (then + 4 > s->size || (get(s, then, e, 4) == 4 && mp3_header(e, &next) && next.rate == h.rate)) found = from + (int64_t)i;
        }
    }
    if (found < 0) return -1;
    /* with a varying rate the first frame holds how many follow: Xing (or Info), or VBRI */
    size_t n = get(s, found, d, 64), xing = h.v1 ? (h.mono ? 21 : 36) : (h.mono ? 13 : 21);
    uint32_t frames = 0;
    if (n == 64 && (!memcmp(d + xing, "Xing", 4) || !memcmp(d + xing, "Info", 4)) && d[xing + 7] & 1) frames = be32(d + xing + 8);
    else if (n == 64 && !memcmp(d + 36, "VBRI", 4)) frames = be32(d + 50);
    if (frames) t->ms = (int64_t)frames * h.samples * 1000 / h.rate;
    else t->ms = (s->size - found) * 8 / h.kbps;
    return 0;
}

/* ------------------------------------------------------------------ FLAC, and Vorbis comments */

static void flac_picture(const source *s, int64_t at, int64_t n, tags *t)
{
    uint8_t b[4];                                   /* what it shows; its type and a description, each after a length */
    int64_t p = at + 4, end = at + n;
    for (int k = 0; k < 2; k++) {
        if (p + 4 > end || get(s, p, b, 4) < 4) return;
        p += 4 + (int64_t)be32(b);
    }
    p += 16;                                        /* width, height, depth, colors */
    if (p + 4 > end || get(s, p, b, 4) < 4 || (int64_t)be32(b) > end - p - 4) return;
    keep_cover(t, s, p + 4, be32(b));
}

static size_t unbase64(uint8_t *d, size_t n)        /* in place */
{
    size_t o = 0;
    uint32_t v = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int c = d[i];
        int k = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (k < 0) continue;
        v = v << 6 | (uint32_t)k;
        if ((bits += 6) >= 8) d[o++] = (uint8_t)(v >> (bits -= 8));
    }
    return o;
}

/* who made the file, and how many lines of NAME=text follow, each after its length */
static void comments(const source *s, int64_t at, int64_t n, int cover, tags *t)
{
    uint8_t b[MAX_TEXT + 1];
    int64_t p = at, end = at + n;
    if (n < 8 || get(s, p, b, 4) < 4) return;
    p += 4 + (int64_t)le32(b);
    if (p + 4 > end || get(s, p, b, 4) < 4) return;
    p += 4;
    for (uint32_t left = le32(b); left && p + 4 <= end && get(s, p, b, 4) == 4; left--) {
        int64_t len = le32(b);
        p += 4;
        if (len > end - p) return;
        static const char *const names[6] = { "TITLE=", "ARTIST=", "ALBUM=", "TRACKNUMBER=", "DISCNUMBER=", "METADATA_BLOCK_PICTURE=" };
        size_t got = get(s, p, b, len < (int64_t)sizeof b - 1 ? (size_t)len : sizeof b - 1);
        b[got] = 0;
        for (int k = 0; k < 6; k++) {
            size_t w = strlen(names[k]);
            if (got < w || strncasecmp((char *)b, names[k], w)) continue;
            if (k < 3) keep(k == 0 ? &t->title : k == 1 ? &t->artist : &t->album, text(b + w, got - w, UTF8));
            else if (k < 5) keep_number(k == 3 ? &t->track : &t->disc, text(b + w, got - w, UTF8));
            else if (cover && !t->cover && len <= MAX_PACKET) {
                uint8_t *d = copy(s, p + (int64_t)w, (size_t)len - w);
                if (!d) continue;
                source pic = { -1, d, (int64_t)unbase64(d, (size_t)len - w) };
                flac_picture(&pic, 0, pic.size, t);
                free(d);
            }
        }
        p += len;
    }
}

static int flac(const source *s, int64_t at, int cover, tags *t)
{
    uint8_t h[4], d[18];
    if (get(s, at, h, 4) < 4 || memcmp(h, "fLaC", 4)) return -1;
    at += 4;
    for (int last = 0; !last && get(s, at, h, 4) == 4; ) {
        int64_t n = be24(h + 1);
        int kind = h[0] & 127;
        last = h[0] >> 7;
        at += 4;
        if (kind == 0 && n >= 18 && get(s, at, d, 18) == 18) {
            uint32_t rate = be24(d + 10) >> 4;
            uint64_t frames = (uint64_t)(d[13] & 15) << 32 | be32(d + 14);
            if (rate) t->ms = (int64_t)(frames * 1000 / rate);
        } else if (kind == 4) {
            comments(s, at, n, cover, t);
        } else if (kind == 6 && cover) {
            flac_picture(s, at, n, t);
        }
        at += n;
    }
    return 0;
}

/* ------------------------------------------------------------------ Ogg */

/* The second packet of the stream that starts at 0, malloc'd, put together from its pages. */
static uint8_t *second_packet(const source *s, int64_t at, size_t *size)
{
    uint8_t h[27 + 255], *d = NULL;
    size_t n = 0, cap = 0;
    uint32_t serial = 0;
    int packet = 0;
    for (int page = 0; page < 5000 && packet < 2; page++) {
        size_t got = get(s, at, h, sizeof h), lace;
        if (got < 27 || memcmp(h, "OggS", 4) || got < 27 + (lace = h[26])) break;
        int64_t body = at + 27 + (int64_t)lace, all = 0;
        if (!page) serial = le32(h + 14);
        int ours = le32(h + 14) == serial;
        for (size_t i = 0; i < lace; i++) {
            size_t k = h[27 + i];
            if (ours && packet == 1) {
                if (n + k + 1 > cap) {
                    uint8_t *more = n + k < MAX_PACKET ? realloc(d, cap = 2 * cap + 65536) : NULL;
                    if (!more) { free(d); return NULL; }
                    d = more;
                }
                if (get(s, body + all, d + n, k) < k) { free(d); return NULL; }
                n += k;
            }
            all += (int64_t)k;
            if (ours && k < 255) packet++;
        }
        at = body + all;
    }
    if (packet < 2) { free(d); return NULL; }       /* cut short */
    *size = n;
    return d;
}

static int ogg(const source *s, int64_t at, int cover, tags *t)
{
    uint8_t h[27 + 1 + 64];
    if (get(s, at, h, sizeof h) < 27 + 1 + 19 || memcmp(h, "OggS", 4)) return -1;
    const uint8_t *id = h + 27 + h[26];
    int opus = h[26] <= 8 && !memcmp(id, "OpusHead", 8), vorbis = h[26] <= 8 && !memcmp(id, "\1vorbis", 7);
    uint32_t rate = opus ? 48000 : vorbis ? le32(id + 12) : 0, skip = opus ? le16(id + 10) : 0;
    if (!opus && !vorbis) return 0;                 /* something else: it may still play */
    size_t n;
    uint8_t *d = second_packet(s, at, &n);
    if (d && n > 8 && !memcmp(d, opus ? "OpusTags" : "\3vorbis", opus ? 8 : 7)) {
        source in = { -1, d, (int64_t)n };
        comments(&in, opus ? 8 : 7, (int64_t)n - (opus ? 8 : 7), cover, t);
    }
    free(d);
    /* the last page says how many frames there were until its end */
    size_t tail = s->size < 1 << 16 ? (size_t)s->size : 1 << 16;
    if ((d = copy(s, s->size - (int64_t)tail, tail))) {
        for (size_t i = tail > 14 ? tail - 14 : 0; i-- > 0; ) {
            if (memcmp(d + i, "OggS", 4)) continue;
            uint64_t frames = (uint64_t)le32(d + i + 10) << 32 | le32(d + i + 6);
            if (rate && frames < (uint64_t)1 << 48 && frames > skip) { t->ms = (int64_t)((frames - skip) * 1000 / rate); break; }
        }
        free(d);
    }
    return 0;
}

/* ------------------------------------------------------------------ MP4 */

/* the atom called name in at..end of s: where its body starts, and *stop; or -1 */
static int64_t atom(const source *s, int64_t at, int64_t end, const char *name, int64_t *stop)
{
    uint8_t h[16];
    for (int k = 0; k < 10000 && at + 8 <= end && get(s, at, h, 8) == 8; k++) {
        int64_t n = be32(h), head = 8;
        if (n == 1 && get(s, at, h, 16) == 16) { n = (int64_t)(be64(h + 8) & INT64_MAX); head = 16; }
        else if (n == 0) n = end - at;
        if (n < head || n > end - at) return -1;
        if (!memcmp(h + 4, name, 4)) { *stop = at + n; return at + head; }
        at += n;
    }
    return -1;
}

static int mp4(const source *s, int cover, tags *t)
{
    uint8_t d[32];
    int64_t end, p, e;
    if (get(s, 0, d, 8) < 8 || memcmp(d + 4, "ftyp", 4)) return -1;
    int64_t moov = atom(s, 0, s->size, "moov", &end);
    if (moov < 0) return 0;
    if ((p = atom(s, moov, end, "mvhd", &e)) >= 0 && get(s, p, d, 32) == 32) {
        uint32_t scale = be32(d + (d[0] ? 20 : 12));
        uint64_t len = d[0] ? be64(d + 24) : be32(d + 16);
        if (scale && len < (uint64_t)1 << 48) t->ms = (int64_t)(len * 1000 / scale);
    }
    int64_t list = atom(s, moov, end, "udta", &end);
    if (list >= 0) list = atom(s, list, end, "meta", &end);
    if (list >= 0) list = atom(s, list + 4, end, "ilst", &end);
    static const char *const names[6] = { "\251nam", "\251ART", "\251alb", "trkn", "disk", "covr" };
    for (int k = 0; list >= 0 && k < (cover ? 6 : 5); k++) {
        uint8_t b[MAX_TEXT];
        if ((p = atom(s, list, end, names[k], &e)) < 0 || (p = atom(s, p, e, "data", &e)) < 0) continue;
        p += 8;                                     /* what kind of data, and the country */
        if (k == 5) { keep_cover(t, s, p, e - p); continue; }
        size_t n = e > p ? get(s, p, b, e - p < (int64_t)sizeof b ? (size_t)(e - p) : sizeof b) : 0;
        if (k < 3) keep(k == 0 ? &t->title : k == 1 ? &t->artist : &t->album, text(b, n, UTF8));
        else if (n >= 4) *(k == 3 ? &t->track : &t->disc) = (int)be16(b + 2);
    }
    return 0;
}

/* ------------------------------------------------------------------ WAV */

static int wav(const source *s, tags *t)
{
    uint8_t h[12];
    uint32_t rate = 0;                              /* bytes a second */
    if (get(s, 0, h, 12) < 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return -1;
    int64_t at = 12;
    for (int k = 0; k < 10000 && get(s, at, h, 8) == 8; k++) {
        int64_t n = le32(h + 4);
        if (!memcmp(h, "fmt ", 4) && get(s, at + 8, h, 12) == 12) rate = le32(h + 8);
        else if (!memcmp(h, "data", 4)) {
            if (n > s->size - at - 8) n = s->size - at - 8;
            if (rate) t->ms = n * 1000 / rate;
            break;
        }
        at += 8 + n + (n & 1);
    }
    return 0;
}

/* ------------------------------------------------------------------ all of them */

int tags_read(int fd, int cover, tags *t)
{
    source s = { fd, NULL, lseek(fd, 0, SEEK_END) };
    memset(t, 0, sizeof *t);
    if (s.size < 12) return -1;
    int64_t at = id3v2(&s, 0, cover, t);
    if (!flac(&s, at, cover, t) || !ogg(&s, at, cover, t) || !mp4(&s, cover, t) || !wav(&s, t)) return 0;
    if (mp3(&s, at, t)) { tags_free(t); return -1; }
    id3v1(&s, t);
    return 0;
}

void tags_free(tags *t)
{
    free(t->title); free(t->artist); free(t->album); free(t->cover);
    memset(t, 0, sizeof *t);
}
