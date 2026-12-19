/* capk compressed sound: a file's first sound track, through Android's extractor and codec
 * (AMediaExtractor, AMediaCodec), as floats at the rate and with the channels that the app asks
 * for. The codec gives what the file has; mixing and resampling are here. */
#include "capk.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Resampling: each output sample is a sum of the input's around it, weighted by a sinc, which
   ZEROS zero crossings to either side a Kaiser window has brought to 0. */
#define ZEROS 32
#define FINE 256                        /* steps from one zero crossing to the next, and from one input frame */
#define PASS 0.96                       /* how much of the band is kept: it takes some to fade out */
#define CHUNK 4096                      /* frames taken in at a time */

/* the codec's sample formats, Android's AudioFormat.ENCODING_PCM_* */
enum { PCM_16 = 2, PCM_8 = 3, PCM_FLOAT = 4, PCM_24 = 21, PCM_32 = 22 };

struct capk_decoder {
    capk_decode_info info;
    int rate, channels;                 /* what the app wants */
    AMediaExtractor *ex;
    AMediaCodec *codec;
    int src_rate, src_channels, pcm;    /* what the codec gives */
    int fed, ended, failed;             /* the codec has the last input; gave the last output */
    int64_t from_us;                    /* after a seek: what is before this is dropped */

    ssize_t held;                       /* the codec's output buffer being read, or -1 */
    const uint8_t *at;                  /* its frames not read yet */
    int left;

    /* the resampler, in use when the rates differ */
    float *rows;                        /* the weights of the input around a place, for each of FINE places
                                           from one frame to the next; made for rows_rate */
    int rows_rate;
    float *in;                          /* input frames, n of them, the first ones silence */
    int n, cap, half, done;             /* half: frames needed on each side; done: the last ones are in */
    double cut;                         /* the cutoff, 1: the input's whole band */
    uint64_t pos, step;                 /* the next output frame's place in in, 32.32 fixed point */
};

/* ------------------------------------------------------------------ the codec's samples */

static int sample_size(int pcm)
{
    return pcm == PCM_8 ? 1 : pcm == PCM_16 ? 2 : pcm == PCM_24 ? 3 : 4;
}

static float sample_at(const uint8_t *p, int pcm)
{
    if (pcm == PCM_FLOAT) { float f; memcpy(&f, p, 4); return f; }
    if (pcm == PCM_16) { int16_t v; memcpy(&v, p, 2); return (float)v / 32768; }
    if (pcm == PCM_8) return (float)(p[0] - 128) / 128;
    uint32_t v = pcm == PCM_24 ? (uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24
                               : (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return (float)(int32_t)v / 2147483648.0f;
}

/* n frames of the held buffer into out, with the app's number of channels */
static void take(capk_decoder *d, float *out, int n)
{
    int in = d->src_channels, to = d->channels, size = sample_size(d->pcm);
    for (int i = 0; i < n; i++, d->at += in * size, out += to) {
        float l = sample_at(d->at, d->pcm), r = in > 1 ? sample_at(d->at + size, d->pcm) : l;
        if (in > 2) {
            /* surround: front left, front right, center, bass, then pairs from back or side */
            float mid = in == 4 ? 0 : sample_at(d->at + 2 * size, d->pcm) * 0.7f, sum = in == 4 ? 1 : 1.7f;
            l += mid;
            r += mid;
            for (int k = in == 4 ? 2 : in == 5 ? 3 : 4; k + 1 < in; k += 2) {
                l += 0.7f * sample_at(d->at + k * size, d->pcm);
                r += 0.7f * sample_at(d->at + (k + 1) * size, d->pcm);
                sum += 0.7f;
            }
            l /= sum;
            r /= sum;
        }
        if (to == 1) out[0] = (l + r) / 2;
        else for (int k = 0; k < to; k++) out[k] = k == 0 ? l : k == 1 ? r : 0;
    }
    d->left -= n;
}

static void let_go(capk_decoder *d)
{
    if (d->held >= 0) AMediaCodec_releaseOutputBuffer(d->codec, (size_t)d->held, false);
    d->held = -1;
    d->left = 0;
}

static void resampler_reset(capk_decoder *d);

static void read_format(capk_decoder *d)
{
    AMediaFormat *f = AMediaCodec_getOutputFormat(d->codec);
    int32_t v;
    int rate = d->src_rate;
    if (!f) return;
    if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, &v) && v > 0) d->src_rate = v;
    if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &v) && v > 0) d->src_channels = v;
    d->pcm = AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_PCM_ENCODING, &v) ? v : PCM_16;
    AMediaFormat_delete(f);
    if (rate != d->src_rate) resampler_reset(d);
}

/* hold an output buffer that has frames left to read: 1, or 0 at the end, or -1 */
static int hold(capk_decoder *d)
{
    int64_t give_up = capk_now_ns() + 5000000000;
    while (!d->left) {
        let_go(d);
        if (d->failed) return -1;
        if (d->ended) return 0;
        capk__codec_feed(d->ex, d->codec, &d->fed);
        AMediaCodecBufferInfo b;
        ssize_t i = AMediaCodec_dequeueOutputBuffer(d->codec, &b, 10000);
        if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { read_format(d); continue; }
        if (i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER && capk_now_ns() < give_up) continue;
        if (i < 0) {
            LOGE("decode: the %s codec stopped: %d", d->info.codec, (int)i);
            d->failed = 1;
            return -1;
        }
        d->held = i;
        if (b.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) d->ended = 1;
        size_t size = 0;
        const uint8_t *p = AMediaCodec_getOutputBuffer(d->codec, (size_t)i, &size);
        int frame = d->src_channels * sample_size(d->pcm);
        if (!p || b.size <= 0) continue;
        d->at = p + b.offset;
        d->left = b.size / frame;
        if (d->from_us >= 0) {                  /* after a seek, the first buffers come from before it */
            int64_t drop = ((d->from_us - b.presentationTimeUs) * d->src_rate + 500000) / 1000000;
            if (drop >= d->left) { d->left = 0; continue; }
            if (drop > 0) { d->at += drop * frame; d->left -= (int)drop; }
            d->from_us = -1;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ the resampler */

static double bessel0(double x)                 /* the Kaiser window's I0 */
{
    double sum = 1, term = 1;
    for (int k = 1; k < 40; k++) { term *= x / 2 / k; sum += term * term; }
    return sum;
}

static int make_rows(capk_decoder *d)
{
    const double pi = 3.14159265358979323846, beta = 8;
    int n = 2 * d->half;
    double *sinc = calloc((ZEROS + 2) * FINE + 2, sizeof *sinc);        /* half of it, windowed */
    float *more = realloc(d->rows, (size_t)(FINE + 1) * (size_t)n * sizeof *more);
    if (more) d->rows = more;
    if (!sinc || !more) { free(sinc); return -1; }
    for (int i = 0; i < ZEROS * FINE; i++) {
        double x = (double)i / FINE, r = x / ZEROS;
        sinc[i] = (i ? sin(pi * x) / (pi * x) : 1) * bessel0(beta * sqrt(1 - r * r)) / bessel0(beta);
    }
    for (int i = 0; i <= FINE; i++) for (int k = 0; k < n; k++) {
        double x = fabs(k - d->half + 1 - (double)i / FINE) * d->cut * FINE;
        int j = (int)x;
        d->rows[i * n + k] = (float)((sinc[j] + (sinc[j + 1] - sinc[j]) * (x - j)) * d->cut);
    }
    free(sinc);
    d->rows_rate = d->src_rate;
    return 0;
}

/* start over with silence before the first frame, for the rates as they are now */
static void resampler_reset(capk_decoder *d)
{
    d->n = d->done = 0;
    if (d->src_rate == d->rate) return;
    d->cut = PASS * (d->src_rate > d->rate ? (double)d->rate / d->src_rate : 1);
    d->half = (int)ceil(ZEROS / d->cut);
    d->step = (((uint64_t)d->src_rate << 32) + (uint64_t)d->rate - 1) / (uint64_t)d->rate;  /* up: no frame too many */
    int cap = 2 * d->half + 2 * CHUNK;
    if (cap > d->cap) {
        float *more = realloc(d->in, (size_t)cap * (size_t)d->channels * sizeof *more);
        if (!more) { d->failed = 1; return; }
        d->in = more;
        d->cap = cap;
    }
    if (d->rows_rate != d->src_rate && make_rows(d)) { d->failed = 1; return; }
    memset(d->in, 0, (size_t)d->half * (size_t)d->channels * sizeof *d->in);
    d->n = d->half;
    d->pos = (uint64_t)d->half << 32;
}

/* more input, or failed is set */
static void more_in(capk_decoder *d)
{
    int ch = d->channels, old = (int)(d->pos >> 32) - d->half;
    if (old > 0) {                              /* what no output needs any more */
        if (old > d->n) old = d->n;
        memmove(d->in, d->in + old * ch, (size_t)(d->n - old) * (size_t)ch * sizeof *d->in);
        d->n -= old;
        d->pos -= (uint64_t)old << 32;
    }
    int got = hold(d);
    if (got < 0 || d->src_rate == d->rate) return;      /* the rate may have changed */
    if (!got) {                                 /* silence after the last frame */
        memset(d->in + d->n * ch, 0, (size_t)d->half * (size_t)ch * sizeof *d->in);
        d->n += d->half;
        d->done = 1;
        return;
    }
    int n = d->cap - d->half - d->n;
    if (n > d->left) n = d->left;
    take(d, d->in + d->n * ch, n);
    d->n += n;
}

/* the output frame at pos */
static void resample(capk_decoder *d, float *out)
{
    enum { STEP = (1 << 30) / FINE * 4 };       /* of pos, from one of the rows to the next */
    int ch = d->channels, n = 2 * d->half;
    uint32_t frac = (uint32_t)d->pos;
    const float *a = d->rows + (size_t)(frac / STEP) * (size_t)n, *b = a + n, *p = d->in + ((int)(d->pos >> 32) - d->half + 1) * ch;
    float f = (float)(frac % STEP) / STEP;
    if (ch == 2) {                              /* what is asked for mostly: written out, it is much faster */
        float l = 0, r = 0;
        for (int k = 0; k < n; k++) {
            float w = a[k] + (b[k] - a[k]) * f;
            l += w * p[2 * k];
            r += w * p[2 * k + 1];
        }
        out[0] = l;
        out[1] = r;
    } else {
        for (int c = 0; c < ch; c++) out[c] = 0;
        for (int k = 0; k < n; k++) for (int c = 0; c < ch; c++) out[c] += (a[k] + (b[k] - a[k]) * f) * p[k * ch + c];
    }
    d->pos += d->step;
}

/* ------------------------------------------------------------------ the app's side */

int capk_decode_read(capk_decoder *d, float *out, int frames)
{
    int made = 0;
    while (made < frames) {
        if (d->failed) return made ? made : -1;
        if (d->src_rate == d->rate) {
            int got = hold(d);
            if (got < 0) continue;                      /* failed is set */
            if (!got) break;
            if (d->src_rate != d->rate) continue;       /* the codec's format came only now */
            int n = frames - made < d->left ? frames - made : d->left;
            take(d, out + made * d->channels, n);
            made += n;
        } else if ((int)(d->pos >> 32) + d->half < d->n) {
            resample(d, out + made * d->channels);
            made++;
        } else if (d->done) {
            break;
        } else {
            more_in(d);
        }
    }
    return made;
}

int capk_decode_seek(capk_decoder *d, int64_t ms)
{
    /* from a little earlier: a codec needs a few frames before it is right again */
    int64_t us = ms > 0 ? ms * 1000 : 0, early = us > 100000 ? us - 100000 : 0;
    let_go(d);
    if (AMediaExtractor_seekTo(d->ex, early, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK ||
        AMediaCodec_flush(d->codec) != AMEDIA_OK) {
        LOGE("decode: no seek to %lld ms", (long long)ms);
        d->failed = 1;
        return -1;
    }
    d->fed = d->ended = d->failed = 0;
    d->from_us = us ? us : -1;
    resampler_reset(d);
    return 0;
}

const capk_decode_info *capk_decode_about(const capk_decoder *d) { return &d->info; }

void capk_decode_close(capk_decoder *d)
{
    if (!d) return;
    let_go(d);
    if (d->codec) { AMediaCodec_stop(d->codec); AMediaCodec_delete(d->codec); }
    if (d->ex) AMediaExtractor_delete(d->ex);
    free(d->rows);
    free(d->in);
    free(d);
}

/* the first sound track, selected, and what it is; NULL if there is none */
static AMediaFormat *pick_track(capk_decoder *d)
{
    size_t n = AMediaExtractor_getTrackCount(d->ex);
    for (size_t i = 0; i < n; i++) {
        AMediaFormat *f = AMediaExtractor_getTrackFormat(d->ex, i);
        const char *mime;
        if (f && AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime) && !strncmp(mime, "audio/", 6) &&
            AMediaExtractor_selectTrack(d->ex, i) == AMEDIA_OK) {
            snprintf(d->info.codec, sizeof d->info.codec, "%s", mime + 6);
            return f;
        }
        if (f) AMediaFormat_delete(f);
    }
    return NULL;
}

capk_decoder *capk_decode_open(int fd, int rate, int channels)
{
    int64_t size;
    AMediaExtractor *ex = capk__codec_file(fd, &size);
    int ok = ex && rate > 0 && channels > 0 && channels <= CAPK_DECODE_CHANNELS;
    capk_decoder *d = ok ? calloc(1, sizeof *d) : NULL;
    AMediaFormat *f = NULL;
    const char *what = "not a sound file";
    if (d) {
        d->rate = rate;
        d->channels = channels;
        d->held = -1;
        d->from_us = -1;
        d->pcm = PCM_16;
        d->ex = ex;
        f = pick_track(d);
    } else if (ex) {
        AMediaExtractor_delete(ex);
    }
    if (f) {
        char mime[sizeof d->info.codec + 8];
        int32_t v = 0;
        int64_t us = 0;
        snprintf(mime, sizeof mime, "audio/%s", d->info.codec);
        if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, &v)) d->src_rate = v;
        if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &v)) d->src_channels = v;
        if (AMediaFormat_getInt64(f, AMEDIAFORMAT_KEY_DURATION, &us) && us > 0) d->info.ms = us / 1000;
        if (AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, &v) && v > 0) d->info.kbps = v / 1000;
        else if (d->info.ms) d->info.kbps = (int)(size * 8 / d->info.ms);
        d->info.rate = d->src_rate;
        d->info.channels = d->src_channels;
        /* floats keep what a 24-bit file has; a codec that cannot do that gives 16 bits. For
           audio/raw this says what is in the file instead. */
        if (strcmp(d->info.codec, "raw")) AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_PCM_ENCODING, PCM_FLOAT);
        what = "no codec for it";
        ok = d->src_rate > 0 && d->src_channels > 0 && (d->codec = AMediaCodec_createDecoderByType(mime)) != NULL &&
             AMediaCodec_configure(d->codec, f, NULL, NULL, 0) == AMEDIA_OK && AMediaCodec_start(d->codec) == AMEDIA_OK;
        AMediaFormat_delete(f);
        if (ok) resampler_reset(d);
        if (ok && !d->failed) return d;
    }
    LOGE("decode: %s%s%s", what, d && *d->info.codec ? ": " : "", d ? d->info.codec : "");
    if (d && d->codec) { AMediaCodec_delete(d->codec); d->codec = NULL; }
    capk_decode_close(d);
    return NULL;
}
