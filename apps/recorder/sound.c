#include "sound.h"
#include <fcntl.h>
#include <media/NdkMediaExtractor.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define KBPS 96
#define ROOM (1u << 18)                 /* samples between two threads: 5 s at 48 kHz */

/* samples from one thread to another: in only grows for the one, out for the other */
typedef struct { float d[ROOM]; uint32_t in, out; } ring;

/* a lock, 0 at first; the audio thread only ever tries it */
static int try_lock(int *l) { return !__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE); }
static void lock(int *l) { while (!try_lock(l)) usleep(500); }
static void unlock(int *l) { PUT(l, 0); }

/* 0..255 from silence, -54 dB, to as loud as it gets */
static uint8_t loud(float peak)
{
    float v = 1 + 20 * log10f(peak + 1e-9f) / 54;
    return (uint8_t)(255 * (v < 0 ? 0 : v > 1 ? 1 : v));
}

/* ------------------------------------------------------------------ recording */

static struct {
    ring r;
    capk_app *app;
    void (*over)(int bad);
    int fd, rate, held, stop, bad, lost;
    float before;                       /* the last sample, and how far past it the next one is, if the */
    double at;                          /* microphone changed to one with another rate */
    int64_t frames;                     /* recorded */
    uint8_t level[512];                 /* the last ones, round and round */
    int nlevels;
} rec;

/* on AAudio's thread */
static void take(void *user, const float *in, int frames, int channels, int rate)
{
    (void)user; (void)channels;
    if (GET(&rec.held)) return;
    uint32_t at = rec.r.in, out = GET(&rec.r.out);
    if (rate == rec.rate) {
        for (int i = 0; i < frames; i++, at++) {
            if (at - out == ROOM) { __atomic_add_fetch(&rec.lost, frames - i, __ATOMIC_RELAXED); break; }
            rec.r.d[at % ROOM] = in[i];
        }
    } else if (frames > 0) {
        double step = (double)rate / rec.rate;
        for (; rec.at < frames && at - out < ROOM; rec.at += step, at++) {
            int i = (int)rec.at;
            float a = i ? in[i - 1] : rec.before;
            rec.r.d[at % ROOM] = a + (in[i] - a) * (float)(rec.at - i);
        }
        rec.at = rec.at > frames ? rec.at - frames : 0;
        rec.before = in[frames - 1];
    }
    PUT(&rec.r.in, at);
}

static void rec_work(void *data)
{
    (void)data;
    capk_encoder *e = capk_encode_open(rec.fd, rec.rate, 1, KBPS);
    int bad = !e, block = rec.rate / LEVELS_A_SECOND, k = 0;
    float peak = 0;
    for (;;) {
        int stop = GET(&rec.stop);                      /* what came before it is still written */
        uint32_t out = rec.r.out, n = GET(&rec.r.in) - out;
        if (!n && stop) break;
        if (!n) { usleep(20000); continue; }
        if (n > ROOM - out % ROOM) n = ROOM - out % ROOM;
        if (n > 4096) n = 4096;
        const float *d = rec.r.d + out % ROOM;
        for (uint32_t i = 0; i < n; i++) {
            if (fabsf(d[i]) > peak) peak = fabsf(d[i]);
            if (++k < block) continue;
            rec.level[rec.nlevels % (int)sizeof rec.level] = loud(peak);
            PUT(&rec.nlevels, rec.nlevels + 1);
            k = 0;
            peak = 0;
        }
        if (!bad && capk_encode_write(e, d, (int)n)) bad = 1;
        PUT(&rec.bad, bad);
        if (!bad) PUT(&rec.frames, rec.frames + n);
        PUT(&rec.r.out, out + n);
    }
    if (e && capk_encode_close(e)) bad = 1;
    PUT(&rec.bad, bad);
}

static void rec_done(void *data)
{
    (void)data;
    if (rec.lost) LOGE("recorder: %d frames were lost", rec.lost);
    LOGI("recorder: recorded %lld ms%s", (long long)rec_ms(), rec.bad ? ", not all of it written" : "");
    rec.over(rec.bad);
}

int rec_start(capk_app *a, const char *path, void (*over)(int bad))
{
    rec.app = a;
    rec.over = over;
    rec.r.in = rec.r.out = 0;
    rec.held = rec.stop = rec.bad = rec.lost = rec.nlevels = 0;
    rec.frames = 0;
    rec.at = 0;
    rec.before = 0;
    rec.rate = 48000;                                   /* until it is known; take() may come at once */
    capk_audio_relaxed(1);
    rec.held = 1;
    int rate = capk_audio_record(a, 1, take, NULL);
    capk_audio_relaxed(0);
    if (rate <= 0) { capk_audio_record_stop(a); return -1; }
    rec.fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (rec.fd >= 0 && (rate == 48000 || rate == 44100 || rate == 32000 || rate == 16000)) rec.rate = rate;
    if (rec.fd < 0 || capk_thread(rec_work, rec_done, NULL)) {
        if (rec.fd >= 0) close(rec.fd);
        capk_audio_record_stop(a);
        return -1;
    }
    PUT(&rec.held, 0);
    return 0;
}
void rec_hold(int held) { PUT(&rec.held, held); }
void rec_stop(capk_app *a)
{
    capk_audio_record_stop(a);
    PUT(&rec.stop, 1);
}
int rec_failed(void) { return GET(&rec.bad); }
int64_t rec_ms(void) { return GET(&rec.frames) * 1000 / (rec.rate ? rec.rate : 1); }
int rec_levels(uint8_t *d, int n)
{
    int have = GET(&rec.nlevels), all = (int)sizeof rec.level;
    if (n > all - 1) n = all - 1;
    if (n > have) n = have;
    for (int i = 0; i < n; i++) d[i] = rec.level[(have - n + i) % all];
    return n;
}

/* ------------------------------------------------------------------ playing */

/* One player at a time. Its thread fills the ring; a jump in the file empties it, for which the lock is:
   fill() only tries it, and is silent for that moment. */
static struct {
    ring r;
    char path[512];
    pthread_t thread;
    int lock, running, on, rate, quit, ended, finished;
    int64_t seek;                       /* ms to go to, or -1 */
    int64_t from;                       /* ms: where the ring's first frame since the last jump is */
    uint32_t first;                     /* and its number */
} play;                                 /* seek is -1 from play_open on */

static void fill(void *user, float *out, int frames, int channels, int rate)
{
    (void)user; (void)channels; (void)rate;
    int n = 0;
    if (try_lock(&play.lock)) {
        uint32_t at = play.r.out, in = GET(&play.r.in);
        if (GET(&play.seek) < 0) {
            int ended = GET(&play.ended);
            for (; n < frames && at != in; n++, at++) out[n] = play.r.d[at % ROOM];
            PUT(&play.r.out, at);
            if (ended && at == GET(&play.r.in)) PUT(&play.finished, 1);
        }
        unlock(&play.lock);
    }
    memset(out + n, 0, (size_t)(frames - n) * sizeof *out);
}

static void *play_work(void *data)
{
    (void)data;
    capk_decoder *d = capk_decode_open(open(play.path, O_RDONLY | O_CLOEXEC), play.rate, 1);
    if (!d) LOGE("recorder: cannot play it");
    while (!GET(&play.quit)) {
        int64_t to = GET(&play.seek);
        if (to >= 0) {
            if (d) capk_decode_seek(d, to);
            lock(&play.lock);
            play.first = play.r.out = play.r.in;
            play.from = to;
            PUT(&play.ended, !d);
            PUT(&play.finished, 0);
            __atomic_compare_exchange_n(&play.seek, &to, -1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);    /* unless it moved on */
            unlock(&play.lock);
            continue;
        }
        uint32_t in = play.r.in, room = (uint32_t)play.rate / 2 - (in - GET(&play.r.out));
        if (play.ended || room > ROOM || room < 1024) { usleep(10000); continue; }
        uint32_t most = ROOM - in % ROOM;
        int want = most < 1024 ? (int)most : 1024, n = capk_decode_read(d, play.r.d + in % ROOM, want);
        if (n > 0) PUT(&play.r.in, in + (uint32_t)n);
        if (n < want) PUT(&play.ended, 1);
    }
    capk_decode_close(d);
    return NULL;
}

/* the sound out, and its thread, end; where it is stays in from */
static void silence(capk_app *a)
{
    if (!play.running) return;
    play.from = play_ms();
    capk_audio_stop(a);
    PUT(&play.quit, 1);
    pthread_join(play.thread, NULL);
    play.running = play.on = 0;
    play.first = play.r.out;
    play.seek = -1;
    capk_audio_focus(a, 0);
}

int play_open(const char *path)
{
    if (access(path, R_OK)) return -1;
    strncpy(play.path, path, sizeof play.path - 1);
    play.from = 0;
    play.first = play.r.out;
    play.seek = -1;
    return 0;
}
void play_close(capk_app *a) { silence(a); play.from = 0; }

void play_go(capk_app *a, int on)
{
    if (!on) { silence(a); return; }
    if (play.on) return;
    play.seek = play.from;
    play.quit = play.ended = play.finished = 0;
    capk_audio_focus(a, 1);
    capk_audio_relaxed(1);
    play.rate = capk_audio_start(a, 1, fill, NULL);
    capk_audio_relaxed(0);
    if (play.rate > 0 && !pthread_create(&play.thread, NULL, play_work, NULL)) { play.running = play.on = 1; return; }
    capk_audio_stop(a);
    play.seek = -1;
}

int play_on(capk_app *a)
{
    if (play.on && GET(&play.finished)) { silence(a); play.from = 0; LOGI("recorder: played to the end"); }
    return play.on;
}
void play_seek(int64_t ms)
{
    if (play.running) PUT(&play.seek, ms < 0 ? 0 : ms);
    else play.from = ms < 0 ? 0 : ms;
}
int64_t play_ms(void)
{
    int64_t to = GET(&play.seek);
    if (to >= 0 || !play.running) return to >= 0 ? to : play.from;
    lock(&play.lock);
    int64_t ms = play.from + (int64_t)(play.r.out - play.first) * 1000 / play.rate;
    unlock(&play.lock);
    return ms;
}

/* ------------------------------------------------------------------ files looked through */

uint8_t peaks[PEAKS];
static int npeaks;
typedef struct { char path[512]; int gone, ms; } look;       /* gone: another file is looked at by now */
static look *now;

static void look_work(void *data)
{
    enum { RATE = 48000 };                              /* the memos' own: resampling would take far longer than the rest */
    look *l = data;
    int64_t t0 = capk_now_ns(), ms = length_of(l->path), all = ms * RATE / 1000, at = 0;
    capk_decoder *d = ms > 0 ? capk_decode_open(open(l->path, O_RDONLY | O_CLOEXEC), RATE, 1) : NULL;
    static int one;                                     /* the one before may still be at it */
    float part[1024], peak = 0;
    /* a codec takes 2 ms for each of its 47 frames a second, and 40 ms to jump: from two minutes on, only a
       bit of each part is heard, so that this never takes more than some 12 s */
    int64_t some = all / PEAKS > RATE / 2 ? 8192 : 0;
    int n = 0, k = 0;
    lock(&one);
    if (!GET(&l->gone)) { memset(peaks, 0, sizeof peaks); PUT(&npeaks, 0); }
    while (d && k < PEAKS && !GET(&l->gone) && (n = capk_decode_read(d, part, 1024)) > 0)
        for (int i = 0; i < n; i++, at++) {
            if (fabsf(part[i]) > peak) peak = fabsf(part[i]);
            if (k >= PEAKS || (some ? at + 1 < some : at < all * (k + 1) / PEAKS)) continue;
            if (GET(&l->gone)) break;
            peaks[k++] = loud(peak);
            PUT(&npeaks, k);
            peak = 0;
            if (!some) continue;
            at = 0;
            if (capk_decode_seek(d, ms * k / PEAKS)) k = PEAKS;
            break;
        }
    unlock(&one);
    capk_decode_close(d);
    l->ms = (int)((capk_now_ns() - t0) / 1000000);
}
static void look_done(void *data)
{
    look *l = data;
    if (l == now) {
        now = NULL;
        LOGI("recorder: looked through it, %d parts in %d ms", npeaks, l->ms);
        npeaks = PEAKS;                                 /* what is missing at the end is silence */
    }
    free(l);
}
void peaks_of(const char *path)
{
    if (now) PUT(&now->gone, 1);
    now = NULL;
    look *l = path ? calloc(1, sizeof *l) : NULL;
    /* one that is gone writes no more once it sees so, and the next one starts after it */
    if (l) strncpy(l->path, path, sizeof l->path - 1);
    PUT(&npeaks, 0);
    memset(peaks, 0, sizeof peaks);
    if (l && capk_thread(look_work, look_done, l)) { free(l); l = NULL; }
    now = l;
}
int peaks_done(void) { return GET(&npeaks); }

int64_t length_of(const char *path)
{
    int64_t size, us = -1;
    AMediaExtractor *ex = capk__codec_file(open(path, O_RDONLY | O_CLOEXEC), &size);
    AMediaFormat *f = ex && AMediaExtractor_getTrackCount(ex) ? AMediaExtractor_getTrackFormat(ex, 0) : NULL;
    if (f && !AMediaFormat_getInt64(f, AMEDIAFORMAT_KEY_DURATION, &us)) us = -1;
    if (f) AMediaFormat_delete(f);
    if (ex) AMediaExtractor_delete(ex);
    return us < 0 ? -1 : us / 1000;
}
