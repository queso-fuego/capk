/* capk film: the camera's picture and the microphone's sound into an MP4 file. In camera.c's video mode the
 * session has a second window beside the live picture's: the input of an H.264 encoder (AMediaCodec), so
 * the pictures go from the camera to it without a copy.
 *
 * Threads: take() is on AAudio's, and passes the sound on through a ring. film_work, one for each film,
 * takes the encoder's frames and the sound, and writes both and the index (mp4.c). What ends a film (the
 * app, a pause, another app that takes the camera) does so on the main thread, in ending(); the film then
 * is the thread's alone, and the camera opens again with another encoder.
 *
 * Time: the pictures have the camera's, which is that of CLOCK_MONOTONIC or, on some phones, of
 * CLOCK_BOOTTIME; the sound has marks, beside the ring, of when some of its samples were heard. */
#include "capk.h"
#include <math.h>
#include <media/NdkMediaCodec.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MIC "android.permission.RECORD_AUDIO"
#define ROOM (1u << 18)                 /* samples: 5 s */
#define MARKS 1024u
#define GAP 0.06                        /* s of sound that did not come, until silence is put there */
#define PATIENCE 3000000000LL           /* ns without a frame at the end */
#define KBPS_SOUND 96
#define DELAY 2048                      /* samples that Android's AAC encoder has before the first */

typedef struct { uint32_t at; int64_t ns; } mark;

typedef struct film {
    capk_app *app;
    AMediaCodec *codec;
    ANativeWindow *window;
    int w, h, on;                       /* on: it is recorded */
    int file, index;
    capk_film_fn *over;
    void *user;
    capk__film_head head;
    int stop, failed;                   /* between the threads */
    int64_t ms;

    /* the thread's */
    int begun, bad;
    int64_t first_us, last_us, off_us;  /* the pictures' times; off_us: from the camera's clock */
    capk_encoder *aac;
    int64_t fed, aus;                   /* samples given to the encoder; frames it made */
    uint32_t mark_out;
    mark now;                           /* the last mark up to where the ring is read */

    /* the sound on its way: in and mark_in only grow for take(), out for the thread */
    int rate;                           /* 0: none */
    uint32_t in, out, mark_in;
    int heard;
    float before;                       /* as in the recorder: another rate than was promised */
    double at;
    mark last;
    mark marks[MARKS];
    float d[ROOM];
} film;

static film *cur;                       /* the one that the camera is open for; NULL: closed, or no video */

/* ------------------------------------------------------------------ the sound */

/* on AAudio's thread */
static void take(void *user, const float *in, int frames, int channels, int rate)
{
    film *f = user;
    (void)channels;
    if (GET(&f->stop) || frames <= 0) return;
    int64_t ns = capk__audio_in_ns(frames);
    uint32_t at = f->in, room = ROOM - (at - GET(&f->out));
    if (f->heard) {
        double gap = (double)(ns - f->last.ns) / 1e9 - (double)(at - f->last.at) / f->rate;
        if (gap > GAP) {
            uint32_t n = gap * f->rate > room ? room : (uint32_t)(gap * f->rate);
            for (uint32_t i = 0; i < n; i++, at++) f->d[at % ROOM] = 0;
            room -= n;
        }
    }
    f->heard = 1;
    f->last = (mark){ at, ns };
    f->marks[f->mark_in % MARKS] = f->last;
    PUT(&f->mark_in, f->mark_in + 1);
    double step = (double)rate / f->rate;
    for (; f->at < frames && room; f->at += step, at++, room--) {
        int i = (int)f->at;
        float a = i ? in[i - 1] : f->before;
        f->d[at % ROOM] = rate == f->rate ? in[i] : a + (in[i] - a) * (float)(f->at - i);
    }
    f->at = f->at > frames ? f->at - frames : 0;
    f->before = in[frames - 1];
    PUT(&f->in, at);
}

/* when the ring's sample `at` was heard, us */
static int64_t heard_us(film *f, uint32_t at)
{
    uint32_t in = GET(&f->mark_in);
    while (f->mark_out != in && (int32_t)(f->marks[f->mark_out % MARKS].at - at) <= 0) f->now = f->marks[f->mark_out++ % MARKS];
    return (f->now.ns + (int64_t)((double)(int32_t)(at - f->now.at) * 1e9 / f->rate)) / 1000;
}

static void put_frame(film *f, const uint8_t *d, size_t n, uint32_t kind, int64_t us)
{
    capk__film_line l = { (uint32_t)n, kind, us };
    if (f->bad) return;
    for (size_t k = 0; k < n; ) {
        ssize_t w = write(f->file, d + k, n - k);
        if (w <= 0) { f->bad = 1; LOGE("film: it cannot be written: is the phone full?"); return; }
        k += (size_t)w;
    }
    if (write(f->index, &l, sizeof l) != sizeof l) f->bad = 1;
}

static int put_sound(void *user, const uint8_t *d, size_t n)
{
    film *f = user;
    /* its first sample's time, from the one that is read next */
    int64_t back = f->fed - f->aus++ * 1024;
    put_frame(f, d, n, CAPK__SOUND, heard_us(f, f->out) - back * 1000000 / f->rate);
    return f->bad ? -1 : 0;
}

/* what was heard up to until_us, into the encoder; before the first picture there is none */
static void feed_sound(film *f, int64_t until_us)
{
    while (f->aac && !f->bad) {
        uint32_t out = f->out, n = GET(&f->in) - out;
        if (!n) return;
        int64_t us = heard_us(f, out);
        if (us >= until_us) return;
        if (us < f->first_us) {
            int64_t skip = (f->first_us - us) * f->rate / 1000000 + 1;
            PUT(&f->out, out + (skip < n ? (uint32_t)skip : n));
            continue;
        }
        if (n > ROOM - out % ROOM) n = ROOM - out % ROOM;
        if (n > 1024) n = 1024;
        f->fed += n;
        PUT(&f->out, out + n);                          /* read just now: take() is seconds away from it */
        if (capk_encode_write(f->aac, f->d + out % ROOM, (int)n)) f->bad = 1;
    }
}

/* ------------------------------------------------------------------ the pictures */

static void put_picture(film *f, const uint8_t *d, const AMediaCodecBufferInfo *info)
{
    if (info->flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) {
        if (!f->begun && !capk__mp4_parameters(d, (size_t)info->size, &f->head)
            && write(f->index, &f->head, sizeof f->head) == sizeof f->head) f->begun = 1;
        return;
    }
    int64_t us = info->presentationTimeUs;
    int key = (info->flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME) != 0;
    if (!f->begun || (!f->first_us && !key)) return;
    if (!f->first_us) {                                 /* which clock is it? */
        int64_t mono = capk_now_ns() / 1000, boot = capk_boot_ns() / 1000;
        f->off_us = llabs(us - mono) <= llabs(us - boot) ? 0 : mono - boot;
        f->first_us = us + f->off_us;
        LOGI("film: the first picture, %lld ms after it was taken%s", (long long)(mono - f->first_us) / 1000,
             f->off_us ? ", by the other clock" : "");
    }
    us += f->off_us;
    uint8_t *units = malloc((size_t)info->size * 4 / 3 + 4);
    if (!units) { f->bad = 1; return; }
    size_t n = capk__mp4_units(d, (size_t)info->size, units);
    if (n) put_frame(f, units, n, key ? CAPK__KEY : CAPK__PICTURE, us);
    free(units);
    f->last_us = us;
    if (!f->bad) PUT(&f->ms, (us - f->first_us) / 1000);
}

static void film_work(void *data)
{
    film *f = data;
    int64_t seen = capk_now_ns();
    if (f->rate && !(f->aac = capk__encode_to(put_sound, f, f->rate, 1, KBPS_SOUND))) f->head.rate = 0;
    for (int over = 0; !over && !f->bad; ) {
        AMediaCodecBufferInfo info;
        ssize_t i = AMediaCodec_dequeueOutputBuffer(f->codec, &info, 10000);
        if (i >= 0) {
            size_t room = 0;
            uint8_t *d = AMediaCodec_getOutputBuffer(f->codec, (size_t)i, &room);
            if (d && info.size > 0) put_picture(f, d + info.offset, &info);
            AMediaCodec_releaseOutputBuffer(f->codec, (size_t)i, false);
            over = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;
            seen = capk_now_ns();
        } else if (i != AMEDIACODEC_INFO_TRY_AGAIN_LATER && i != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED
                   && i != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            LOGE("film: the encoder stopped (%d)", (int)i);
            f->bad = 1;
        } else if (GET(&f->stop) && capk_now_ns() - seen > PATIENCE) {
            over = 1;                                   /* what there is, is kept */
        }
        if (f->first_us) feed_sound(f, INT64_MAX);
    }
    PUT(&f->failed, f->bad);                            /* the app hears of it, and stops the camera's part */
    while (!GET(&f->stop)) usleep(20000);
    int bad = f->bad;
    if (!bad) feed_sound(f, f->last_us + 33333);
    if (f->aac && capk_encode_close(f->aac) && !bad) LOGE("film: the sound's end is missing");
    f->aac = NULL;
    if (capk__mp4_film(f->file, f->index)) f->failed = 2;
}

static void drop(film *f)
{
    if (f->codec) {
        AMediaCodec_stop(f->codec);
        AMediaCodec_delete(f->codec);
    }
    if (f->window) ANativeWindow_release(f->window);
    free(f);
}

static void film_done(void *data)
{
    film *f = data;
    capk_film_fn *over = f->over;
    int bad = f->failed == 2 ? -1 : f->failed;
    capk_app *a = f->app;
    void *user = f->user;
    drop(f);
    over(a, user, bad);
    capk_redraw(a);
}

/* ------------------------------------------------------------------ what camera.c calls */

static AMediaCodec *make_encoder(int w, int h, int high)
{
    AMediaCodec *c = AMediaCodec_createEncoderByType("video/avc");
    if (!c) return NULL;
    AMediaFormat *m = AMediaFormat_new();
    AMediaFormat_setString(m, AMEDIAFORMAT_KEY_MIME, "video/avc");
    AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_WIDTH, w);
    AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_HEIGHT, h);
    AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0x7f000789);        /* from a surface */
    AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_FRAME_RATE, 30);
    AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_BIT_RATE, (int32_t)((int64_t)w * h * 15 / 2));    /* 1080p: 15.5 Mbps */
    AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, 1);
    if (high) AMediaFormat_setInt32(m, AMEDIAFORMAT_KEY_PROFILE, 8);
    media_status_t s = AMediaCodec_configure(c, m, NULL, NULL, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    AMediaFormat_delete(m);
    if (s == AMEDIA_OK) return c;
    AMediaCodec_delete(c);
    return NULL;
}

static ANativeWindow *film_window(int w, int h)
{
    film *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->file = f->index = -1;
    f->w = w;
    f->h = h;
    f->codec = make_encoder(w, h, 1);
    if (!f->codec) f->codec = make_encoder(w, h, 0);
    if (!f->codec || AMediaCodec_createInputSurface(f->codec, &f->window) != AMEDIA_OK) {
        LOGE("film: no encoder for %dx%d", w, h);
        f->window = NULL;
        drop(f);
        return NULL;
    }
    cur = f;
    return f->window;
}

static void film_ending(void)
{
    film *f = cur;
    if (!f || !f->on) return;
    if (f->rate) capk_audio_record_stop(f->app);
    AMediaCodec_signalEndOfInputStream(f->codec);
    LOGI("film: it ends, %lld ms", (long long)GET(&f->ms));
    PUT(&f->stop, 1);
    cur = NULL;                                         /* it is its thread's now */
}
static void film_closed(void)
{
    if (cur) drop(cur);
    cur = NULL;
}
static const capk__film_hooks hooks = { film_window, film_ending, film_closed };

/* ------------------------------------------------------------------ what the app calls */

void capk_camera_video(capk_app *a, int on) { (void)a; capk__camera_film(on ? &hooks : NULL); }

int capk_camera_record(capk_app *a, int file, int index, capk_film_fn *over, void *user)
{
    film *f = cur;
    const char *step = "camera";
    if (!f || f->on || file < 0 || index < 0) goto fail;
    step = "file";
    if (capk__mp4_begin(file, 0)) goto fail;
    f->app = a;
    f->over = over;
    f->user = user;
    f->file = file;
    f->index = index;
    if (capk_permission(a, MIC, 0)) {
        f->rate = 48000;                                /* until it is known; take() comes at once */
        PUT(&f->stop, 1);
        capk__audio_camera = 1;
        capk_audio_relaxed(1);
        int rate = capk_audio_record(a, 1, take, f);
        capk_audio_relaxed(0);
        capk__audio_camera = 0;
        f->rate = rate == 48000 || rate == 44100 || rate == 32000 || rate == 16000 ? rate : rate > 0 ? 48000 : 0;
        PUT(&f->stop, 0);
    }
    f->head = (capk__film_head){ .magic = CAPK__FILM, .w = f->w, .h = f->h, .turn = capk__camera_turn(),
                                 .rate = f->rate, .channels = f->rate ? 1 : 0, .delay = f->rate ? DELAY : 0 };
    step = "encoder";
    if (AMediaCodec_start(f->codec) != AMEDIA_OK) goto fail_sound;
    step = "thread";
    if (capk_thread(film_work, film_done, f)) goto fail_sound;
    f->on = 1;
    if (capk__camera_shoot()) {
        LOGE("film: the camera does not send its pictures");
        capk_camera_record_stop(a);                     /* over() then says so */
    }
    LOGI("film: recording %dx%d, turned %d, %s", f->w, f->h, f->head.turn, f->rate ? "with sound" : "without sound");
    return 0;
fail_sound:
    if (f->rate) capk_audio_record_stop(a);
    f->file = f->index = -1;
    capk__camera_reopen();                              /* with another encoder */
fail:
    LOGE("film: it does not start: the %s", step);
    if (file >= 0) close(file);
    if (index >= 0) close(index);
    return -1;
}

void capk_camera_record_stop(capk_app *a) { (void)a; if (cur && cur->on) capk__camera_reopen(); }

int64_t capk_camera_record_ms(capk_app *a)
{
    (void)a;
    if (cur && cur->on && GET(&cur->failed)) capk__camera_reopen();
    return cur && cur->on ? GET(&cur->ms) : -1;
}

int capk_camera_rescue(int file, int index) { return capk__mp4_film(file, index); }
