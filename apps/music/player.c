/* Three threads, with no locks. The main thread sends requests to the decoding one through a
 * pipe, and is told with capk_post what came of them. The decoding thread writes the ring, the
 * audio thread reads it, and each tells the other how far it is with an atomic count of frames.
 * To drop what is in the ring, the decoding thread says where the audio thread is to go on. */
#include "player.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PUT(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define GET(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)
#define RING 65536                      /* frames, a power of two: 1.4 s at 48 kHz */
#define CHUNK 1024                      /* frames decoded at a time */
#ifndef HURRY
#define HURRY 1                         /* how many times too fast it is heard, as in tests/music_test.c */
#endif
#define MARKS 64                        /* songs that can be in the ring at once */

static float ring[RING][2];
static uint64_t written, played;        /* frames ever: the decoding thread's, the audio thread's */
static uint64_t skip_to;                /* the decoding thread's: frames before this are not played */
static int ring_rate, out_rate;         /* the rate the ring is at; and that of the stream, or of the last one */
static int running;                     /* the main thread's */
static int quiet;                       /* the main thread's too */
static unsigned wanted, ready;          /* the turn of the last song asked for, and of what is in the ring: the
                                           old sound is not heard while a new one opens */

/* what went out, in mono, for the spectrum: a while of it, since it is heard only later */
#define HEARD 32768                     /* a power of two */
static float heard[HEARD];
static uint32_t nheard;

/* ------------------------------------------------------------------ the audio thread */

static void fill(void *user, float *out, int frames, int channels, int rate)
{
    static float gain, last[2], off[2];
    static int dry = 1;                 /* it had nothing to play */
    (void)user; (void)channels;         /* 2, as player_run asks */
    int on = GET(&running) && GET(&ready) == GET(&wanted) && GET(&ring_rate) == rate;
    uint64_t r = played, w = GET(&written), skip = GET(&skip_to);       /* after ready, which is set after them */
    int broken = skip > r;              /* the sound does not go on from what was last played */
    if (broken) r = skip;
    float top = GET(&quiet) ? 0.25f : 1;
    float step = 100.0f / (float)rate, fade = 1 - 400.0f / (float)rate;     /* 10 ms up or down; off goes in 2.5 ms */
    uint32_t h = nheard;
    for (int i = 0; i < frames; i++, out += 2) {
        float x[2] = { 0, 0 };
        float to = on ? top : 0;
        gain = gain < to ? (gain + step < to ? gain + step : to) : (gain - step > to ? gain - step : to);
        if (on || gain > 0) {
            int none = r >= w;
            if (none != dry) { dry = none; broken = 1; }
            if (!none) {
                x[0] = ring[r & (RING - 1)][0] * gain;
                x[1] = ring[r & (RING - 1)][1] * gain;
                r++;
            }
        }
        /* a jump in the sound would click: slide from the one to the other */
        for (int k = 0; k < 2; k++) {
            if (broken) off[k] = last[k] - x[k];
            off[k] *= fade;
            x[k] += off[k];
            last[k] = x[k];
        }
        broken = 0;
        out[0] = x[0];
        out[1] = x[1];
        float mono = (x[0] + x[1]) / 2;
        __atomic_store(&heard[h++ % HEARD], &mono, __ATOMIC_RELAXED);
    }
    PUT(&nheard, h);
    PUT(&played, r);
    PUT(&out_rate, rate);
}

/* ------------------------------------------------------------------ the decoding thread */

enum { PLAY, NEXT, STOP, WAKE };        /* requests */
typedef struct { int kind, fd, id, rate; unsigned turn; int64_t ms; } request;

enum { STARTED, ENDED, FAILED };        /* what comes of them */
typedef struct { int kind; unsigned turn; uint64_t frame; capk_decode_info about; } news;   /* turn: which request's */

static int requests[2] = { -1, -1 };
static void on_news(void *data);

static void tell(news n)
{
    news *d = malloc(sizeof *d);
    if (d) { *d = n; if (capk_post(on_news, d)) free(d); }
}

static void decode_work(void *arg)
{
    static float buf[CHUNK][2];
    capk_decoder *d = NULL;
    request now = { 0 };                /* the one that d is from */
    int ended = 0, wait = -1;           /* ms until it is worth looking again; -1: at a request */
    (void)arg;
    for (;;) {
        struct pollfd p = { requests[0], POLLIN, 0 };
        if (poll(&p, 1, wait) < 0 && errno != EINTR) break;
        request q = { .kind = WAKE }, r;
        while (read(requests[0], &r, sizeof r) == (ssize_t)sizeof r) {
            if (r.kind == WAKE) continue;
            if (q.kind != WAKE && q.fd >= 0) close(q.fd);       /* the last one counts */
            q = r;
        }
        if (q.kind != WAKE) {
            int same = d && q.id == now.id && q.rate == now.rate;
            if (!same || q.kind == STOP) { capk_decode_close(d); d = NULL; }
            if (same && q.fd >= 0) close(q.fd);
            else if (q.kind != STOP) d = capk_decode_open(q.fd, q.rate, 2);
            if (d && (same || q.ms) && capk_decode_seek(d, q.ms)) { capk_decode_close(d); d = NULL; }
            now = q;
            ended = 0;
            if (q.kind != NEXT) { PUT(&skip_to, written); PUT(&ring_rate, q.rate); PUT(&ready, q.turn); }
            if (d) tell((news){ STARTED, q.turn, written, *capk_decode_about(d) });
            else if (q.kind != STOP) tell((news){ .kind = FAILED, .turn = q.turn });
        }
        wait = -1;
        if (!d || ended) continue;
        if (written - GET(&played) > RING - CHUNK) {
            /* full: until half of it was heard, so as to wake the phone seldom; or until the old sound is dropped */
            if (GET(&running)) wait = GET(&skip_to) > GET(&played) ? 5 : RING / 2 * 1000 / now.rate / HURRY;
            continue;
        }
        int n = capk_decode_read(d, buf[0], CHUNK);
        for (int i = 0; i < n; i++) memcpy(ring[(written + (uint64_t)i) & (RING - 1)], buf[i], sizeof buf[i]);
        if (n > 0) PUT(&written, written + (uint64_t)n);
        if (n < CHUNK) {
            ended = 1;
            tell((news){ .kind = n < 0 ? FAILED : ENDED, .turn = now.turn });
        } else {
            wait = 0;
        }
    }
    capk_decode_close(d);
}
static void decode_done(void *arg) { (void)arg; LOGE("music: the decoding thread ended"); }

/* ------------------------------------------------------------------ the main thread */

typedef struct { uint64_t frame; int id; int64_t ms; capk_decode_info about; } mark;
static mark marks[MARKS];               /* the songs in the ring, and where each starts */
static int nmarks;
static request asked;                   /* the last request: turn says which news is about it */
static int waiting;                     /* for what comes of it */
static int ended;                       /* the last song in the ring is all there */
static int failed;                      /* an id */
static int streaming;                   /* the stream is open */
static capk_timer closing;
static capk_app *app;

static void on_news(void *data)
{
    news n = *(news *)data;
    free(data);
    if (n.turn != asked.turn) return;               /* something else was asked for since */
    waiting = 0;
    if (n.kind == FAILED) failed = asked.id;
    if (n.kind != STARTED) { ended = 1; return; }
    if (asked.kind != NEXT) nmarks = 0;
    if (nmarks == MARKS) memmove(marks, marks + 1, (size_t)--nmarks * sizeof *marks);
    marks[nmarks++] = (mark){ n.frame, asked.id, asked.ms, n.about };
    ended = 0;
}

static int send(request q)
{
    if (requests[0] < 0) {
        if (pipe2(requests, O_CLOEXEC | O_NONBLOCK)) { LOGE("music: no pipe"); requests[0] = -1; return -1; }
        if (capk_thread(decode_work, decode_done, NULL)) {
            close(requests[0]); close(requests[1]);
            requests[0] = requests[1] = -1;
            return -1;
        }
    }
    return write(requests[1], &q, sizeof q) == (ssize_t)sizeof q ? 0 : -1;
}

static void ask(int kind, int fd, int id, int64_t ms)
{
    int rate = kind == NEXT ? asked.rate : GET(&out_rate);
    asked = (request){ kind, fd, id, rate ? rate : 48000, asked.turn + 1, ms };
    failed = ended = 0;
    waiting = kind != STOP;
    if (kind != NEXT) { nmarks = 0; PUT(&wanted, asked.turn); }
    if (send(asked)) { if (fd >= 0) close(fd); waiting = 0; failed = id; }
}

void player_next(int fd, int id) { ask(NEXT, fd, id, 0); }
void player_stop(void) { if (requests[0] >= 0) ask(STOP, -1, 0, 0); }

static void on_closing(void *data) { (void)data; capk_audio_stop(app); streaming = 0; }

int player_run(capk_app *a, int on)
{
    app = a;
    if (on) {
        capk_timer_stop(&closing);
        capk_audio_relaxed(1);
        if (!streaming) {
            int rate = capk_audio_start(a, 2, fill, NULL);
            if (rate <= 0) return -1;
            PUT(&out_rate, rate);
            streaming = 1;
        }
    } else if (streaming) {
        capk_timer_start(&closing, 500, on_closing, NULL);
    }
    PUT(&running, on);
    if (on && requests[0] >= 0) send((request){ .kind = WAKE, .fd = -1 });
    return 0;
}

void player_quiet(int on) { PUT(&quiet, on); }

void player_play(capk_app *a, int fd, int id, int64_t ms, int on)
{
    PUT(&wanted, asked.turn + 1);               /* the old song ends here, even if it was held */
    if (on) player_run(a, 1);                   /* before ask, which needs the stream's rate */
    ask(PLAY, fd, id, ms > 0 ? ms : 0);
}

void player_now(player_state *st)
{
    memset(st, 0, sizeof *st);
    st->failed = failed;
    failed = 0;
    if (waiting && asked.kind == PLAY) { st->id = asked.id; st->ms = asked.ms; return; }
    if (!nmarks) return;
    uint64_t at = GET(&played), skip = GET(&skip_to);
    if (skip > at) at = skip;
    while (nmarks > 1 && marks[1].frame <= at) memmove(marks, marks + 1, (size_t)--nmarks * sizeof *marks);
    const mark *m = &marks[0];
    st->id = m->id;
    st->about = m->about;
    st->ms = m->ms + (int64_t)((at - m->frame) * 1000 / (uint64_t)asked.rate);
    if (st->about.ms && st->ms > st->about.ms) st->ms = st->about.ms;
    st->wants_next = ended;
    st->done = ended && !waiting && at >= GET(&written);
    st->lost = streaming && GET(&running) && GET(&out_rate) != asked.rate;
}

int player_heard(float *out, int n)
{
    int rate = GET(&out_rate);
    if (!rate) return 0;
    int64_t late = (int64_t)capk_audio_latency() * rate / 1000;
    if (late > HEARD - 2 * PLAYER_HEARD) late = HEARD - 2 * PLAYER_HEARD;   /* what is older is written over */
    uint32_t h = GET(&nheard) - (uint32_t)late;
    for (int i = 0; i < n; i++)
        __atomic_load(&heard[(h - (uint32_t)n + (uint32_t)i) % HEARD], &out[i], __ATOMIC_RELAXED);
    return rate;
}
