/* capk sound written: floats through Android's AAC encoder (AMediaCodec) into a stream of frames, each
 * with a header of its own (ADTS), so that the file can be played up to its last frame whatever ends the
 * app. mp4.c makes an M4A file of such a stream. */
#include "capk.h"
#include <media/NdkMediaCodec.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATIENCE 5000000000LL           /* ns without a step of the codec: it is stuck */

struct capk_encoder {
    AMediaCodec *codec;
    int (*put)(void *user, const uint8_t *d, size_t n);     /* takes a frame: 0 or -1 */
    void *user;
    int fd, rate, rate_index, channels, failed;             /* fd: -1 with another put */
    int64_t frames;                     /* given to the codec */
};

/* ADTS has these rates only, by their place here */
static const int rates[] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000 };

/* one frame of n bytes into the stream, after its header */
static int write_frame(void *user, const uint8_t *d, size_t n)
{
    capk_encoder *e = user;
    uint8_t f[8192];
    size_t all = n + 7;
    if (all > sizeof f) return -1;
    f[0] = 0xff;                                        /* the sync word, MPEG-4, no CRC */
    f[1] = 0xf1;
    f[2] = (uint8_t)(1 << 6 | e->rate_index << 2 | e->channels >> 2);           /* AAC LC */
    f[3] = (uint8_t)((e->channels & 3) << 6 | (int)(all >> 11));
    f[4] = (uint8_t)(all >> 3);
    f[5] = (uint8_t)((all & 7) << 5 | 0x1f);            /* a buffer fullness of all ones: not told */
    f[6] = 0xfc;
    memcpy(f + 7, d, n);
    for (size_t k = 0; k < all; ) {
        ssize_t w = write(e->fd, f + k, all - k);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { LOGE("encode: write: %s", w < 0 ? strerror(errno) : "disk full"); return -1; }
        k += (size_t)w;
    }
    return 0;
}

/* writes what the codec has ready, waiting at most wait_us for the first: 1 after the last of all, -1 */
static int drain(capk_encoder *e, int64_t wait_us)
{
    for (;; wait_us = 0) {
        AMediaCodecBufferInfo info;
        ssize_t i = AMediaCodec_dequeueOutputBuffer(e->codec, &info, wait_us);
        if (i == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED || i == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return 0;
        if (i < 0) return -1;
        size_t room = 0;
        uint8_t *d = AMediaCodec_getOutputBuffer(e->codec, (size_t)i, &room);
        int bad = 0;
        if (d && info.size > 0 && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG))
            bad = e->put(e->user, d + info.offset, (size_t)info.size);
        AMediaCodec_releaseOutputBuffer(e->codec, (size_t)i, 0);
        if (bad) return -1;
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) return 1;
    }
}

static int find_rate(int rate)
{
    int k = 0, known = sizeof rates / sizeof *rates;
    while (k < known && rates[k] != rate) k++;
    return k < known ? k : -1;
}

capk_encoder *capk__encode_to(int (*put)(void *, const uint8_t *, size_t), void *user, int rate, int channels, int kbps)
{
    int k = find_rate(rate);
    capk_encoder *e = k >= 0 && channels >= 1 && channels <= 2 ? calloc(1, sizeof *e) : NULL;
    if (e) e->codec = AMediaCodec_createEncoderByType("audio/mp4a-latm");
    if (!e || !e->codec) {
        LOGE("encode: no encoder for %d Hz, %d channels", rate, channels);
        free(e);
        return NULL;
    }
    e->put = put;
    e->user = user;
    e->fd = -1;
    e->rate = rate;
    e->rate_index = k;
    e->channels = channels;
    AMediaFormat *f = AMediaFormat_new();
    AMediaFormat_setString(f, AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_SAMPLE_RATE, rate);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_CHANNEL_COUNT, channels);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_BIT_RATE, kbps * 1000);
    AMediaFormat_setInt32(f, AMEDIAFORMAT_KEY_AAC_PROFILE, 2);          /* LC */
    media_status_t s = AMediaCodec_configure(e->codec, f, NULL, NULL, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    if (s == AMEDIA_OK) s = AMediaCodec_start(e->codec);
    AMediaFormat_delete(f);
    if (s != AMEDIA_OK) {
        LOGE("encode: the encoder does not start (%d)", (int)s);
        AMediaCodec_delete(e->codec);
        free(e);
        return NULL;
    }
    return e;
}

capk_encoder *capk_encode_open(int fd, int rate, int channels, int kbps)
{
    capk_encoder *e = fd >= 0 ? capk__encode_to(write_frame, NULL, rate, channels, kbps) : NULL;
    if (e) { e->fd = fd; e->user = e; }
    else if (fd >= 0) close(fd);
    return e;
}

/* an input buffer with what of in fits, or with the end of it all (in NULL); how many frames, or -1 */
static int feed(capk_encoder *e, const float *in, int frames)
{
    ssize_t i;
    for (int64_t t0 = capk_now_ns(); (i = AMediaCodec_dequeueInputBuffer(e->codec, 5000)) < 0; )
        if (drain(e, 0) || capk_now_ns() - t0 > PATIENCE) return -1;
    size_t room = 0;
    uint8_t *d = AMediaCodec_getInputBuffer(e->codec, (size_t)i, &room);
    int n = d ? (int)(room / 2) / e->channels : 0;
    if (n > frames) n = frames;
    for (int k = 0; in && k < n * e->channels; k++) {
        float v = in[k] * 32767;
        int16_t x = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        memcpy(d + 2 * k, &x, 2);
    }
    uint64_t us = (uint64_t)(e->frames * 1000000 / e->rate);
    e->frames += n;
    if (AMediaCodec_queueInputBuffer(e->codec, (size_t)i, 0, (size_t)(n * e->channels * 2), us,
                                     in ? 0 : AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != AMEDIA_OK) return -1;
    return n || !in ? n : -1;
}

int capk_encode_write(capk_encoder *e, const float *in, int frames)
{
    while (frames > 0 && !e->failed) {
        int n = feed(e, in, frames);
        if (n < 0 || drain(e, 0)) { e->failed = 1; break; }
        in += n * e->channels;
        frames -= n;
    }
    return e->failed ? -1 : 0;
}

int capk_encode_close(capk_encoder *e)
{
    if (!e) return -1;
    int over = e->failed || feed(e, NULL, 0) < 0 ? -1 : 0;
    for (int64_t t0 = capk_now_ns(); !over; ) {
        over = drain(e, 10000);
        if (!over && capk_now_ns() - t0 > PATIENCE) over = -1;
    }
    AMediaCodec_stop(e->codec);
    AMediaCodec_delete(e->codec);
    if (e->fd >= 0 && (fsync(e->fd) | close(e->fd))) over = -1;
    free(e);
    return over == 1 ? 0 : -1;
}
