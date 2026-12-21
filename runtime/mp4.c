/* capk MP4: what encoders make, put into a file as other apps want it (ISO/IEC 14496-12, -14 and -15): a
 * stream of AAC frames (ADTS, from encode.c) into an M4A file, and a film's pictures and sound (film.c) into
 * an MP4 file.
 *
 * An MP4 file is the frames one after the other, and at its end the tables that say where each is. A film's
 * frames go into the file as they come, and a line on each into another file, the index. The tables are made
 * of that when the film is over, or later if the app was ended before.
 *
 * Android's AMediaMuxer does as much, but its file is lost if the app is ended, and it passes each frame to
 * a thread of its own, which takes a minute for an hour of sound; this takes less than a second. Plain C,
 * tested on the build machine. */
#include "capk.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FRAME 1024                      /* samples in each AAC frame */
#define A_CHUNK 50                      /* frames of one track that the file has one place for, at most */
#define CLOCK 90000                     /* pictures' times: a second */
#define DATA_AT 40                      /* where the frames begin */

typedef struct { uint8_t *d; size_t n, room; int bad; } bytes;

static void put(bytes *b, const void *d, size_t n)
{
    if (b->room - b->n < n) {
        size_t room = 2 * b->room + n + 1024;
        uint8_t *more = b->bad ? NULL : realloc(b->d, room);
        if (!more) { b->bad = 1; return; }
        b->d = more;
        b->room = room;
    }
    memcpy(b->d + b->n, d, n);
    b->n += n;
}
static void p32(bytes *b, uint32_t v)                   /* big-endian, as all of it */
{
    uint8_t d[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    put(b, d, 4);
}
static void p16s(bytes *b, unsigned v, unsigned w) { p32(b, v << 16 | w); }

/* a box: its size, set when it ends, its name, and what is in it */
static size_t begin(bytes *b, const char *name) { size_t at = b->n; p32(b, 0); put(b, name, 4); return at; }
static void end(bytes *b, size_t at)
{
    uint32_t n = (uint32_t)(b->n - at);
    for (int i = 0; i < 4 && !b->bad; i++) b->d[at + (size_t)i] = (uint8_t)(n >> (24 - 8 * i));
}

/* what comes one after the other from the file's place `at` */
typedef struct {
    uint32_t n, room;
    uint64_t all;                       /* bytes */
    uint32_t *size;                     /* of each frame */
    uint64_t *at;                       /* where it is */
    uint32_t *len;                      /* pictures: how long it shows, and is it whole by itself */
    uint8_t *key;
    uint32_t rate;                      /* a second, for len; sound: the samples */
    uint64_t length;                    /* all of it, in that */
    uint32_t late, skip;                /* it begins so much after the film does, and so much into the track */
    int rate_index, channels;           /* sound */
    int w, h, turn;                     /* pictures: degrees clockwise to turn them upright */
    const uint8_t *sps, *pps;
    size_t nsps, npps;
} track;

static void free_track(track *t) { free(t->size); free(t->at); free(t->len); free(t->key); }

static int add_frame(track *t, uint64_t at, uint32_t size)
{
    if (t->n == t->room) {
        size_t room = 2 * (size_t)t->room + 4096;
        uint32_t *more = realloc(t->size, room * sizeof *more);
        if (more) t->size = more;
        uint64_t *places = more ? realloc(t->at, room * sizeof *places) : NULL;
        if (!places) return -1;
        t->at = places;
        t->room = (uint32_t)room;
    }
    t->at[t->n] = at;
    t->size[t->n++] = size;
    t->all += size;
    return 0;
}

/* sample-to-chunk and the chunks' places: a chunk is what lies in one piece, up to A_CHUNK frames */
static void put_chunks(bytes *b, const track *t)
{
    bytes places = { 0 };
    uint32_t chunks = 0, before = 0, lines = 0;
    size_t at = begin(b, "stsc"), count = b->n + 4;
    p32(b, 0); p32(b, 0);
    for (uint32_t i = 0; i < t->n; ) {
        uint32_t k = i + 1;
        while (k < t->n && k - i < A_CHUNK && t->at[k] == t->at[k - 1] + t->size[k - 1]) k++;
        p32(&places, (uint32_t)(t->at[i] >> 32)); p32(&places, (uint32_t)t->at[i]);
        chunks++;
        if (k - i != before) { p32(b, chunks); p32(b, before = k - i); p32(b, 1); lines++; }
        i = k;
    }
    for (int i = 0; i < 4 && !b->bad; i++) b->d[count + (size_t)i] = (uint8_t)(lines >> (24 - 8 * i));
    end(b, at);
    at = begin(b, "co64"); p32(b, 0); p32(b, chunks);
    if (places.bad) b->bad = 1; else put(b, places.d, places.n);
    end(b, at);
    free(places.d);
}

static void put_sound(bytes *b, const track *t)         /* how it is decoded */
{
    size_t at = begin(b, "mp4a");
    p32(b, 0); p32(b, 1); p32(b, 0); p32(b, 0);
    p16s(b, (unsigned)t->channels, 16); p32(b, 0); p32(b, t->rate < 65536 ? t->rate << 16 : 0);
    size_t esds = begin(b, "esds");
    uint32_t bps = (uint32_t)(t->all * 8 * t->rate / t->length);
    uint8_t es[] = { 0, 0, 0, 0, 3, 25, 0, 0, 0, 4, 17, 0x40, 0x15, 0, 0x20, 0,         /* AAC; buffers of 8 KiB */
        (uint8_t)(bps >> 24), (uint8_t)(bps >> 16), (uint8_t)(bps >> 8), (uint8_t)bps,
        (uint8_t)(bps >> 24), (uint8_t)(bps >> 16), (uint8_t)(bps >> 8), (uint8_t)bps,
        5, 2, (uint8_t)(2 << 3 | t->rate_index >> 1), (uint8_t)((t->rate_index & 1) << 7 | t->channels << 3), 6, 1, 2 };
    put(b, es, sizeof es);
    end(b, esds);
    end(b, at);
}

static void put_pictures(bytes *b, const track *t)
{
    size_t at = begin(b, "avc1");
    p32(b, 0); p32(b, 1);
    p32(b, 0); p32(b, 0); p32(b, 0); p32(b, 0);
    p16s(b, (unsigned)t->w, (unsigned)t->h);
    p32(b, 0x480000); p32(b, 0x480000);                 /* 72 dpi */
    p32(b, 0); p16s(b, 1, 0);
    for (int i = 0; i < 7; i++) p32(b, 0);              /* no name: 32 bytes, 2 before these and 2 after */
    p16s(b, 0, 24);
    put(b, "\xff\xff", 2);
    size_t avc = begin(b, "avcC");
    uint8_t h[8] = { 1, t->sps[1], t->sps[2], t->sps[3], 0xff, 0xe1, (uint8_t)(t->nsps >> 8), (uint8_t)t->nsps };
    put(b, h, 8);
    put(b, t->sps, t->nsps);
    uint8_t p[3] = { 1, (uint8_t)(t->npps >> 8), (uint8_t)t->npps };
    put(b, p, 3);
    put(b, t->pps, t->npps);
    if (t->sps[1] == 100 || t->sps[1] == 110 || t->sps[1] == 122) {     /* the high profiles: 4:2:0, 8 bits */
        static const uint8_t high[4] = { 0xfd, 0xf8, 0xf8, 0 };
        put(b, high, 4);
    }
    end(b, avc);
    end(b, at);
}

static void put_matrix(bytes *b, int turn)              /* degrees clockwise */
{
    static const int c[4] = { 1, 0, -1, 0 };
    int q = (turn / 90) & 3;
    uint32_t cos = (uint32_t)c[q] << 16, sin = (uint32_t)c[(q + 3) & 3] << 16;
    p32(b, cos); p32(b, sin); p32(b, 0);
    p32(b, 0u - sin); p32(b, cos); p32(b, 0);
    p32(b, 0); p32(b, 0); p32(b, 0x40000000);
}

/* runs of the same length */
static void put_times(bytes *b, const track *t)
{
    size_t at = begin(b, "stts"), count = b->n + 4;
    uint32_t lines = 0;
    p32(b, 0); p32(b, 0);
    for (uint32_t i = 0, k; i < t->n; i = k) {
        for (k = i + 1; t->len ? k < t->n && t->len[k] == t->len[i] : k < t->n; k++) { }
        p32(b, k - i); p32(b, t->len ? t->len[i] : FRAME);
        lines++;
    }
    for (int i = 0; i < 4 && !b->bad; i++) b->d[count + (size_t)i] = (uint8_t)(lines >> (24 - 8 * i));
    end(b, at);
}

/* what the file has: where each frame is, and how to decode them. The film's clock is `rate`. */
static void put_moov(bytes *b, const track *tracks, int n, uint32_t rate)
{
    uint64_t all = 0, length[2];
    for (int i = 0; i < n; i++) {
        length[i] = (tracks[i].length - tracks[i].skip) * rate / tracks[i].rate;
        if (length[i] + tracks[i].late > all) all = length[i] + tracks[i].late;
    }
    size_t moov = begin(b, "moov"), at = begin(b, "mvhd");
    p32(b, 0); p32(b, 0); p32(b, 0);                    /* no dates */
    p32(b, rate); p32(b, (uint32_t)all);
    p32(b, 0x10000); p32(b, 0x1000000); p32(b, 0); p32(b, 0);           /* speed 1, volume 1 */
    put_matrix(b, 0);
    for (int i = 0; i < 6; i++) p32(b, 0);
    p32(b, (uint32_t)n + 1);                            /* the next track's number */
    end(b, at);
    for (int i = 0; i < n; i++) {
        const track *t = &tracks[i];
        int pictures = t->sps != NULL;
        size_t trak = begin(b, "trak");
        at = begin(b, "tkhd");
        p32(b, 7);                                      /* in use */
        p32(b, 0); p32(b, 0); p32(b, (uint32_t)i + 1); p32(b, 0); p32(b, (uint32_t)(length[i] + t->late));
        p32(b, 0); p32(b, 0); p32(b, 0); p32(b, pictures ? 0 : 0x1000000);
        put_matrix(b, t->turn);
        p32(b, (uint32_t)t->w << 16); p32(b, (uint32_t)t->h << 16);
        end(b, at);
        if (t->late || t->skip) {                       /* when it begins, and with what of it */
            size_t edts = begin(b, "edts");
            at = begin(b, "elst");
            p32(b, 0); p32(b, t->late ? 2 : 1);
            if (t->late) { p32(b, t->late); p32(b, 0xffffffff); p32(b, 0x10000); }
            p32(b, (uint32_t)length[i]); p32(b, t->skip); p32(b, 0x10000);
            end(b, at);
            end(b, edts);
        }
        size_t mdia = begin(b, "mdia");
        at = begin(b, "mdhd");
        int wide = t->length >> 32 != 0;
        p32(b, wide ? 1u << 24 : 0); p32(b, 0); p32(b, 0);
        if (wide) { p32(b, 0); p32(b, 0); }
        p32(b, t->rate);
        if (wide) p32(b, (uint32_t)(t->length >> 32));
        p32(b, (uint32_t)t->length);
        p16s(b, 0x55c4, 0);                             /* the language: "und" */
        end(b, at);
        at = begin(b, "hdlr");
        p32(b, 0); p32(b, 0); put(b, pictures ? "vide" : "soun", 4); p32(b, 0); p32(b, 0); p32(b, 0);
        put(b, pictures ? "Video" : "Sound", 6);
        end(b, at);

        size_t minf = begin(b, "minf");
        at = begin(b, pictures ? "vmhd" : "smhd"); p32(b, pictures ? 1 : 0); p32(b, 0);
        if (pictures) p32(b, 0);
        end(b, at);
        size_t dinf = begin(b, "dinf");
        at = begin(b, "dref"); p32(b, 0); p32(b, 1);
        size_t url = begin(b, "url "); p32(b, 1); end(b, url);          /* the data is in this file */
        end(b, at);
        end(b, dinf);
        size_t stbl = begin(b, "stbl");
        at = begin(b, "stsd"); p32(b, 0); p32(b, 1);
        if (pictures) put_pictures(b, t); else put_sound(b, t);
        end(b, at);
        put_times(b, t);
        if (t->key) {                                   /* the pictures to start from */
            uint32_t keys = 0;
            for (uint32_t k = 0; k < t->n; k++) keys += t->key[k];
            at = begin(b, "stss"); p32(b, 0); p32(b, keys);
            for (uint32_t k = 0; k < t->n; k++) if (t->key[k]) p32(b, k + 1);
            end(b, at);
        }
        at = begin(b, "stsz"); p32(b, 0); p32(b, 0); p32(b, t->n);
        for (uint32_t k = 0; k < t->n; k++) p32(b, t->size[k]);
        end(b, at);
        put_chunks(b, t);
        end(b, stbl);
        end(b, minf);
        end(b, mdia);
        end(b, trak);
    }
    end(b, moov);
}

static int write_all(int fd, const uint8_t *d, size_t n)
{
    while (n) {
        ssize_t w = write(fd, d, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { LOGE("mp4: write: %s", w < 0 ? strerror(errno) : "disk full"); return -1; }
        d += w;
        n -= (size_t)w;
    }
    return 0;
}

int capk__mp4_begin(int fd, int sound)
{
    static const uint8_t m4a[] = { 0, 0, 0, 24, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ', 0, 0, 0, 0,
                                   'M', '4', 'A', ' ', 'm', 'p', '4', '2',
                                   0, 0, 0, 1, 'm', 'd', 'a', 't', 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t d[DATA_AT];
    memcpy(d, m4a, DATA_AT);
    if (!sound) { memcpy(d + 8, "mp42", 4); memcpy(d + 16, "isom", 4); }
    return write_all(fd, d, DATA_AT);                   /* mdat's size follows in the last 8 bytes, at the end */
}

/* the frames end at data_end, where the tables go */
static int finish(int fd, const track *tracks, int n, uint32_t rate, uint64_t data_end)
{
    bytes b = { 0 };
    uint8_t size[8];
    put_moov(&b, tracks, n, rate);
    for (int i = 0; i < 8; i++) size[i] = (uint8_t)((data_end - 24) >> (56 - 8 * i));
    int bad = b.bad || ftruncate(fd, (off_t)data_end) || lseek(fd, (off_t)data_end, SEEK_SET) < 0 || write_all(fd, b.d, b.n)
              || lseek(fd, DATA_AT - 8, SEEK_SET) < 0 || write_all(fd, size, 8);
    free(b.d);
    return bad ? -1 : 0;
}

/* ------------------------------------------------------------------ a stream of sound */

/* copies the frames without their headers: 0, or -1 if they cannot be written. The first thing that is no
   whole frame ends it: the file may have been cut off anywhere. */
static int copy_frames(int from, int to, track *s)
{
    enum { ROOM = 1 << 17 };
    static const uint32_t rates[16] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000 };
    uint8_t *in = malloc(ROOM), *out = malloc(ROOM);
    size_t have = 0;
    int r = in && out ? 0 : -1;
    while (!r) {
        ssize_t got = read(from, in + have, ROOM - have);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        have += (size_t)got;
        size_t at = 0, n = 0;
        int over = 0;
        while (have - at >= 7) {
            const uint8_t *h = in + at;
            size_t head = h[1] & 1 ? 7 : 9, all = (size_t)(h[3] & 3) << 11 | (size_t)h[4] << 3 | h[5] >> 5;
            if (h[0] != 0xff || (h[1] & 0xf6) != 0xf0 || all <= head || h[6] & 3) { over = 1; break; }
            if (have - at < all) break;
            if (!s->n) {
                s->rate_index = h[2] >> 2 & 15;
                s->rate = rates[s->rate_index];
                s->channels = (h[2] & 1) << 2 | h[3] >> 6;
            }
            if (add_frame(s, DATA_AT + s->all, (uint32_t)(all - head))) { r = -1; break; }
            memcpy(out + n, h + head, all - head);
            n += all - head;
            at += all;
        }
        if (write_all(to, out, n)) r = -1;
        if (over) break;
        memmove(in, in + at, have -= at);
    }
    free(in);
    free(out);
    return r;
}

int capk_encode_m4a(int from, int to)
{
    track s = { 0 };
    int ok = from >= 0 && to >= 0 && !capk__mp4_begin(to, 1) && !copy_frames(from, to, &s) && s.n && s.rate;
    s.length = (uint64_t)s.n * FRAME;
    ok = ok && !finish(to, &s, 1, s.rate, DATA_AT + s.all);
    if (from >= 0) close(from);
    if (to >= 0 && (fsync(to) | close(to))) ok = 0;
    if (!ok) LOGE("mp4: no M4A was made, of %u frames", (unsigned)s.n);
    free_track(&s);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ a film */

/* an H.264 frame's units, which begin with 00 00 01: the next from *at on, or 0 at the end */
static size_t next_unit(const uint8_t *d, size_t n, size_t *at)
{
    size_t i = *at;
    while (i + 3 <= n && (d[i] || d[i + 1] || d[i + 2] != 1)) i++;
    if (i + 3 > n) return 0;
    *at = i += 3;
    while (i + 3 <= n && (d[i] || d[i + 1] || d[i + 2] > 1)) i++;
    if (i + 3 > n) i = n;
    while (i > *at && !d[i - 1]) i--;                   /* zeros after it are none of it */
    return i - *at;
}

/* the units with their sizes before them instead, as a file has them, without the parameters, which its
   tables have: out has room for n * 4 / 3 + 4 */
size_t capk__mp4_units(const uint8_t *d, size_t n, uint8_t *out)
{
    size_t all = 0;
    for (size_t at = 0, k; (k = next_unit(d, n, &at)); at += k) {
        int kind = d[at] & 31;
        if (kind >= 7 && kind <= 9) continue;
        out[all++] = (uint8_t)(k >> 24); out[all++] = (uint8_t)(k >> 16); out[all++] = (uint8_t)(k >> 8); out[all++] = (uint8_t)k;
        memcpy(out + all, d + at, k);
        all += k;
    }
    return all;
}

int capk__mp4_parameters(const uint8_t *d, size_t n, capk__film_head *f)
{
    for (size_t at = 0, k; (k = next_unit(d, n, &at)); at += k) {
        int kind = d[at] & 31;
        if (kind == 7 && k > 4 && k <= sizeof f->sps) { memcpy(f->sps, d + at, k); f->nsps = (uint32_t)k; }
        if (kind == 8 && k <= sizeof f->pps) { memcpy(f->pps, d + at, k); f->npps = (uint32_t)k; }
    }
    return f->nsps && f->npps ? 0 : -1;
}

/* the index's lines for frames that end by `most` into the tracks; when the sound was heard, for its clock */
typedef struct { int64_t first, sound_first, sound_last; uint64_t end; } times;
static int read_index(int index, const capk__film_head *f, uint64_t most, track *p, track *s, int64_t **us, times *t)
{
    static const int LINES = 1024;
    capk__film_line *line = malloc((size_t)LINES * sizeof *line);
    ssize_t got;
    size_t room = 0;
    int bad = !line || lseek(index, sizeof *f, SEEK_SET) < 0, over = 0;
    t->end = DATA_AT;
    while (!bad && !over && (got = read(index, line, (size_t)LINES * sizeof *line)) > 0)
        for (int i = 0; i < (int)((size_t)got / sizeof *line) && !bad; i++) {
            const capk__film_line *l = &line[i];
            if (t->end + l->size > most) { over = 1; break; }
            if (l->kind == CAPK__SOUND) {
                bad = add_frame(s, t->end, l->size);
                if (s->n == 1) t->sound_first = l->us;
                t->sound_last = l->us;
            } else {
                bad = add_frame(p, t->end, l->size);
                if (!bad && p->room > room) {
                    int64_t *a = realloc(*us, p->room * sizeof *a);
                    if (a) *us = a;
                    uint8_t *k = a ? realloc(p->key, p->room) : NULL;
                    if (k) p->key = k; else bad = 1;
                    room = p->room;
                }
                if (bad) break;
                (*us)[p->n - 1] = l->us;
                p->key[p->n - 1] = l->kind == CAPK__KEY;
            }
            t->end += l->size;
        }
    free(line);
    return bad ? -1 : 0;
}

/* the tables of a film whose frames are in fd: of what is whole up to `most` */
static int make_film(int fd, int index, const capk__film_head *f, uint64_t most)
{
    static const int rates[] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000 };
    track t[2] = { { .rate = CLOCK, .w = f->w, .h = f->h, .turn = f->turn, .sps = f->sps, .pps = f->pps,
                     .nsps = f->nsps, .npps = f->npps }, { .rate = (uint32_t)f->rate, .channels = f->channels } };
    track *p = &t[0], *s = &t[1];
    int64_t *us = NULL;
    times when = { 0 };
    int bad = read_index(index, f, most, p, s, &us, &when) || !p->n || !(p->len = malloc(p->n * sizeof *p->len));
    if (!bad) {
        /* The sound's clock is the microphone's own, and players go by the sound: the pictures' times are
           told in it. It is off by less than a thousandth; anything else is an error in few times. */
        double slow = 1;
        if (s->n > 100) slow = (double)(when.sound_last - when.sound_first) / ((s->n - 1) * (1e6 * FRAME / f->rate));
        if (slow < 0.98 || slow > 1.02) slow = 1;
        uint64_t before = 0;
        for (uint32_t i = 0; i < p->n; i++) {
            /* the last one shows as long as the one before it */
            int64_t next = i + 1 < p->n ? us[i + 1] : i ? 2 * us[i] - us[i - 1] : us[i] + 33333;
            uint64_t at = next > us[0] ? (uint64_t)((double)(next - us[0]) / slow * CLOCK / 1e6 + 0.5) : 0;
            if (at <= before) at = before + 1;          /* times only go on */
            p->len[i] = (uint32_t)(at - before);
            before = at;
        }
        p->length = before;
        if (s->n) {
            while (s->rate_index < 11 && rates[s->rate_index] != f->rate) s->rate_index++;
            s->length = (uint64_t)s->n * FRAME;
            s->skip = s->length > (uint64_t)f->delay ? (uint32_t)f->delay : 0;  /* the encoder's silence before the sound */
            int64_t late = (when.sound_first - us[0]) * CLOCK / 1000000;
            if (late > 0) s->late = (uint32_t)late;
            else s->skip += (uint32_t)((uint64_t)-late * (uint64_t)f->rate / CLOCK);
            if (s->skip >= s->length) { s->skip = 0; s->n = 0; }
        }
        bad = finish(fd, t, s->n ? 2 : 1, CLOCK, when.end);
        if (!bad) LOGI("mp4: %u pictures and %u frames of sound, %lld ms", (unsigned)p->n, (unsigned)s->n, (long long)(before / (CLOCK / 1000)));
    }
    free(us);
    free_track(p);
    free_track(s);
    return bad ? -1 : 0;
}

int capk__mp4_film(int fd, int index)
{
    capk__film_head f;
    off_t end = fd >= 0 ? lseek(fd, 0, SEEK_END) : -1;
    int bad = end < DATA_AT || index < 0 || lseek(index, 0, SEEK_SET) < 0 || read(index, &f, sizeof f) != sizeof f
              || f.magic != CAPK__FILM || f.nsps > sizeof f.sps || f.npps > sizeof f.pps || f.nsps < 4 || (f.rate && f.rate < 8000);
    if (!bad && make_film(fd, index, &f, (uint64_t)end)) {
        /* the phone is full: the tables take the place of the last frames */
        uint64_t less = (uint64_t)end / 20 + (4 << 20);
        bad = (uint64_t)end < less || make_film(fd, index, &f, (uint64_t)end - less);
    }
    if (index >= 0) close(index);
    if (fd >= 0 && (fsync(fd) | close(fd))) bad = 1;
    if (bad) LOGE("mp4: no film was made");
    return bad ? -1 : 0;
}
