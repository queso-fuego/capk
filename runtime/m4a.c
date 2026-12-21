/* capk M4A: a stream of AAC frames (ADTS, from encode.c) put into an MP4 file, as other apps want it
 * (ISO/IEC 14496-12 and -14). Android's AMediaMuxer does so too, but it passes each frame to a thread of
 * its own, which takes a minute for an hour of sound; copying the frames and writing their sizes takes less
 * than a second. Plain C, tested on the build machine. */
#include "capk.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FRAME 1024                      /* samples in each AAC frame */
#define A_CHUNK 50                      /* frames that the file has a place for: about a second */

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

typedef struct { int rate_index, channels; uint32_t n, room, rate; uint16_t *size; uint64_t all; } sound;

static void put_matrix(bytes *b)                        /* the one that changes nothing */
{
    static const uint32_t m[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000 };
    for (int i = 0; i < 9; i++) p32(b, m[i]);
}

/* the sound's description: where each frame is, and how to decode them */
static void put_moov(bytes *b, const sound *s, uint64_t data_at)
{
    uint32_t length = s->n * FRAME, chunks = (s->n + A_CHUNK - 1) / A_CHUNK, rest = s->n % A_CHUNK;
    size_t moov = begin(b, "moov"), at = begin(b, "mvhd");
    p32(b, 0); p32(b, 0); p32(b, 0);                    /* no times */
    p32(b, s->rate); p32(b, length);
    p32(b, 0x10000); p32(b, 0x1000000); p32(b, 0); p32(b, 0);           /* speed 1, volume 1 */
    put_matrix(b);
    for (int i = 0; i < 6; i++) p32(b, 0);
    p32(b, 2);                                          /* the next track's number */
    end(b, at);

    size_t trak = begin(b, "trak");
    at = begin(b, "tkhd");
    p32(b, 7);                                          /* in use */
    p32(b, 0); p32(b, 0); p32(b, 1); p32(b, 0); p32(b, length);
    p32(b, 0); p32(b, 0); p32(b, 0); p32(b, 0x1000000);
    put_matrix(b);
    p32(b, 0); p32(b, 0);
    end(b, at);

    size_t mdia = begin(b, "mdia");
    at = begin(b, "mdhd");
    p32(b, 0); p32(b, 0); p32(b, 0); p32(b, s->rate); p32(b, length);
    p16s(b, 0x55c4, 0);                                 /* the language: "und" */
    end(b, at);
    at = begin(b, "hdlr");
    p32(b, 0); p32(b, 0); put(b, "soun", 4); p32(b, 0); p32(b, 0); p32(b, 0); put(b, "Sound", 6);
    end(b, at);

    size_t minf = begin(b, "minf");
    at = begin(b, "smhd"); p32(b, 0); p32(b, 0); end(b, at);
    size_t dinf = begin(b, "dinf");
    at = begin(b, "dref"); p32(b, 0); p32(b, 1);
    size_t url = begin(b, "url "); p32(b, 1); end(b, url);              /* the data is in this file */
    end(b, at);
    end(b, dinf);

    size_t stbl = begin(b, "stbl"), stsd = begin(b, "stsd");
    p32(b, 0); p32(b, 1);
    at = begin(b, "mp4a");
    p32(b, 0); p32(b, 1); p32(b, 0); p32(b, 0);
    p16s(b, (unsigned)s->channels, 16); p32(b, 0); p32(b, s->rate < 65536 ? s->rate << 16 : 0);
    size_t esds = begin(b, "esds");
    uint32_t bps = (uint32_t)(s->all * 8 * s->rate / length);
    uint8_t es[] = { 0, 0, 0, 0, 3, 25, 0, 0, 0, 4, 17, 0x40, 0x15, 0, 0x20, 0,         /* AAC; buffers of 8 KiB */
        (uint8_t)(bps >> 24), (uint8_t)(bps >> 16), (uint8_t)(bps >> 8), (uint8_t)bps,
        (uint8_t)(bps >> 24), (uint8_t)(bps >> 16), (uint8_t)(bps >> 8), (uint8_t)bps,
        5, 2, (uint8_t)(2 << 3 | s->rate_index >> 1), (uint8_t)((s->rate_index & 1) << 7 | s->channels << 3), 6, 1, 2 };
    put(b, es, sizeof es);
    end(b, esds);
    end(b, at);
    end(b, stsd);
    at = begin(b, "stts"); p32(b, 0); p32(b, 1); p32(b, s->n); p32(b, FRAME); end(b, at);
    at = begin(b, "stsc");                              /* so many frames in each chunk, but for the last */
    p32(b, 0); p32(b, rest && chunks > 1 ? 2 : 1);
    p32(b, 1); p32(b, chunks > 1 ? A_CHUNK : s->n); p32(b, 1);
    if (rest && chunks > 1) { p32(b, chunks); p32(b, rest); p32(b, 1); }
    end(b, at);
    at = begin(b, "stsz"); p32(b, 0); p32(b, 0); p32(b, s->n);
    for (uint32_t i = 0; i < s->n; i++) p32(b, s->size[i]);
    end(b, at);
    at = begin(b, "co64"); p32(b, 0); p32(b, chunks);
    for (uint32_t i = 0; i < s->n; i++) {
        if (i % A_CHUNK == 0) { p32(b, (uint32_t)(data_at >> 32)); p32(b, (uint32_t)data_at); }
        data_at += s->size[i];
    }
    end(b, at);
    end(b, stbl);
    end(b, minf);
    end(b, mdia);
    end(b, trak);
    end(b, moov);
}

static int write_all(int fd, const uint8_t *d, size_t n)
{
    while (n) {
        ssize_t w = write(fd, d, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { LOGE("m4a: write: %s", w < 0 ? strerror(errno) : "disk full"); return -1; }
        d += w;
        n -= (size_t)w;
    }
    return 0;
}

/* copies the frames without their headers: 0, or -1 if they cannot be written. The first thing that is no
   whole frame ends it: the file may have been cut off anywhere. */
static int copy_frames(int from, int to, sound *s)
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
            if (s->n == s->room) {
                uint16_t *more = realloc(s->size, (size_t)(s->room = 2 * s->room + 4096) * sizeof *more);
                if (!more) { r = -1; break; }
                s->size = more;
            }
            memcpy(out + n, h + head, all - head);
            n += all - head;
            s->size[s->n++] = (uint16_t)(all - head);
            s->all += all - head;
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
    static const uint8_t ftyp[] = { 0, 0, 0, 24, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ', 0, 0, 0, 0,
                                    'M', '4', 'A', ' ', 'm', 'p', '4', '2' };
    uint8_t mdat[16] = { 0, 0, 0, 1, 'm', 'd', 'a', 't' };              /* its size follows, in 8 bytes */
    sound s = { 0 };
    bytes b = { 0 };
    int ok = from >= 0 && to >= 0 && !write_all(to, ftyp, sizeof ftyp) && !write_all(to, mdat, sizeof mdat)
             && !copy_frames(from, to, &s) && s.n && s.rate;
    if (ok) {
        put_moov(&b, &s, sizeof ftyp + sizeof mdat);
        uint64_t size = sizeof mdat + s.all;
        for (int i = 0; i < 8; i++) mdat[8 + i] = (uint8_t)(size >> (56 - 8 * i));
        ok = !b.bad && !write_all(to, b.d, b.n) && lseek(to, sizeof ftyp, SEEK_SET) >= 0 && !write_all(to, mdat, sizeof mdat);
    }
    if (from >= 0) close(from);
    if (to >= 0 && (fsync(to) | close(to))) ok = 0;
    if (!ok) LOGE("m4a: none was made, of %u frames", (unsigned)s.n);
    free(s.size);
    free(b.d);
    return ok ? 0 : -1;
}
