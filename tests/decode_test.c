/* runtime/decode.c on the host, with a faked extractor and codec whose "file" is a sum of sines
 * worked out sample by sample: so each float that comes out has a right value. */
#define TEST "decode"
#include "check.h"
#include "capk.h"
#include <fcntl.h>
#include <math.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int __android_log_print(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; return 0; }
int64_t capk_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* ------------------------------------------------------------------ the phone, faked */

#define PACKET 1152                             /* frames in a compressed sample */
static struct {
    int rate, channels, pcm, said_rate, said_channels;  /* said: what the track claims, as HE-AAC's does */
    long frames;
    double hz;
    int breaks_at;                              /* the codec fails at this packet; 0: never */
} file;
static int live;                                /* extractors, codecs and formats not deleted */

static double wave(double t, int ch) { return 0.5 * sin(2 * M_PI * file.hz * t) * (ch % 2 ? -0.5 : 1); }

struct AMediaFormat { int rate, channels, pcm; char mime[32]; };
struct AMediaExtractor { long at; };
typedef struct { long packet; int end, full; } slot;
struct AMediaCodec { slot q[3]; int nq, told, out, ended; long pts; uint8_t in[16], pcm[PACKET * 8 * 4]; };

static AMediaFormat *format(int rate, int channels, int pcm)
{
    AMediaFormat *f = calloc(1, sizeof *f);
    *f = (AMediaFormat){ rate, channels, pcm, "audio/fake" };
    live++;
    return f;
}
media_status_t AMediaFormat_delete(AMediaFormat *f) { live--; free(f); return AMEDIA_OK; }
bool AMediaFormat_getString(AMediaFormat *f, const char *k, const char **s) { *s = f->mime; return !strcmp(k, "mime"); }
bool AMediaFormat_getInt64(AMediaFormat *f, const char *k, int64_t *v)
{
    (void)f;
    *v = file.frames * 1000000 / file.rate;
    return !strcmp(k, "durationUs");
}
bool AMediaFormat_getInt32(AMediaFormat *f, const char *k, int32_t *v)
{
    *v = !strcmp(k, "sample-rate") ? f->rate : !strcmp(k, "channel-count") ? f->channels : !strcmp(k, "pcm-encoding") ? f->pcm : 0;
    return *v != 0;
}
void AMediaFormat_setInt32(AMediaFormat *f, const char *k, int32_t v) { if (!strcmp(k, "pcm-encoding")) f->pcm = v; }

AMediaExtractor *AMediaExtractor_new(void) { live++; return calloc(1, sizeof(AMediaExtractor)); }
media_status_t AMediaExtractor_delete(AMediaExtractor *e) { live--; free(e); return AMEDIA_OK; }
media_status_t AMediaExtractor_setDataSourceFd(AMediaExtractor *e, int fd, off64_t at, off64_t n)
{
    (void)e; (void)fd;
    return at == 0 && n > 0 && file.frames ? AMEDIA_OK : AMEDIA_ERROR_UNSUPPORTED;
}
size_t AMediaExtractor_getTrackCount(AMediaExtractor *e) { (void)e; return 2; }
AMediaFormat *AMediaExtractor_getTrackFormat(AMediaExtractor *e, size_t i)
{
    (void)e;
    AMediaFormat *f = format(file.said_rate ? file.said_rate : file.rate, file.said_channels ? file.said_channels : file.channels, 0);
    if (i == 0) strcpy(f->mime, "video/fake");
    return f;
}
media_status_t AMediaExtractor_selectTrack(AMediaExtractor *e, size_t i) { (void)e; return i == 1 ? AMEDIA_OK : AMEDIA_ERROR_UNKNOWN; }
ssize_t AMediaExtractor_readSampleData(AMediaExtractor *e, uint8_t *b, size_t n)
{
    if (e->at * PACKET >= file.frames || n < sizeof e->at) return -1;
    memcpy(b, &e->at, sizeof e->at);
    return sizeof e->at;
}
int64_t AMediaExtractor_getSampleTime(AMediaExtractor *e) { return e->at * PACKET * 1000000 / file.rate; }
bool AMediaExtractor_advance(AMediaExtractor *e) { e->at++; return e->at * PACKET < file.frames; }
media_status_t AMediaExtractor_seekTo(AMediaExtractor *e, int64_t us, SeekMode mode)
{
    e->at = us * file.rate / 1000000 / PACKET;
    return mode == AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC ? AMEDIA_OK : AMEDIA_ERROR_UNSUPPORTED;
}

AMediaCodec *AMediaCodec_createDecoderByType(const char *mime)
{
    if (strcmp(mime, "audio/fake")) return NULL;
    live++;
    AMediaCodec *c = calloc(1, sizeof *c);
    c->out = -1;
    return c;
}
media_status_t AMediaCodec_delete(AMediaCodec *c) { live--; free(c); return AMEDIA_OK; }
media_status_t AMediaCodec_configure(AMediaCodec *c, const AMediaFormat *f, ANativeWindow *w, AMediaCrypto *y, uint32_t flags)
{
    (void)c; (void)w; (void)y; (void)flags;
    return f->pcm == 4 ? AMEDIA_OK : AMEDIA_ERROR_UNSUPPORTED;
}
media_status_t AMediaCodec_start(AMediaCodec *c) { (void)c; return AMEDIA_OK; }
media_status_t AMediaCodec_stop(AMediaCodec *c) { (void)c; return AMEDIA_OK; }
media_status_t AMediaCodec_flush(AMediaCodec *c)
{
    CHECK(c->out < 0, "flushed with a buffer held");
    c->nq = c->ended = 0;
    return AMEDIA_OK;
}
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *c, int64_t us) { (void)us; return c->nq < 3 ? c->nq : -1; }
uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *c, size_t i, size_t *n) { (void)i; *n = sizeof c->in; return c->in; }
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *c, size_t i, off_t at, size_t n, uint64_t t, uint32_t flags)
{
    slot s = { 0, (flags & 4) != 0, 1 };
    if (n) memcpy(&s.packet, c->in + at, sizeof s.packet);
    CHECK((int)i == c->nq && (!n || t == (uint64_t)(s.packet * PACKET * 1000000 / file.rate)), "a wrong input buffer or time");
    c->q[c->nq++] = s;
    return AMEDIA_OK;
}
static void put(uint8_t *p, double v)
{
    if (file.pcm == 4) { float f = (float)v; memcpy(p, &f, 4); return; }
    if (file.pcm == 3) { *p = (uint8_t)lrint(v * 127 + 128); return; }
    int bytes = file.pcm == 2 ? 2 : file.pcm == 21 ? 3 : 4;
    long long x = llrint(v * (double)(1LL << (bytes * 8 - 1)));
    for (int i = 0; i < bytes; i++) p[i] = (uint8_t)(x >> (8 * i));
}
static int width(void) { return file.pcm == 3 ? 1 : file.pcm == 2 ? 2 : file.pcm == 21 ? 3 : 4; }
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *c, AMediaCodecBufferInfo *b, int64_t us)
{
    static int odd;
    (void)us;
    CHECK(c->out < 0, "a second output buffer asked for");
    if (++odd % 5 == 0 || !c->nq) return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
    if (!c->told) { c->told = 1; return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED; }
    slot s = c->q[0];
    memmove(c->q, c->q + 1, sizeof c->q - sizeof c->q[0]);
    c->nq--;
    if (file.breaks_at && s.packet >= file.breaks_at) return AMEDIA_ERROR_UNKNOWN;
    long from = s.packet * PACKET, n = s.end ? 0 : file.frames - from < PACKET ? file.frames - from : PACKET;
    for (long i = 0; i < n; i++)
        for (int k = 0; k < file.channels; k++)
            put(c->pcm + (i * file.channels + k) * width(), wave((double)(from + i) / file.rate, k));
    *b = (AMediaCodecBufferInfo){ 0, (int32_t)(n * file.channels * width()), s.end ? 0 : from * 1000000 / file.rate, s.end ? 4 : 0 };
    c->out = 7;
    return 7;
}
uint8_t *AMediaCodec_getOutputBuffer(AMediaCodec *c, size_t i, size_t *n) { (void)i; *n = sizeof c->pcm; return c->pcm; }
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *c, size_t i, bool r)
{
    (void)r;
    CHECK((int)i == c->out, "released what was not held");
    c->out = -1;
    return AMEDIA_OK;
}
AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *c) { (void)c; return format(file.rate, file.channels, file.pcm == 2 ? 0 : file.pcm); }

/* ------------------------------------------------------------------ the checks */

static capk_decoder *open_it(int rate, int channels) { return capk_decode_open(open("/proc/self/exe", O_RDONLY), rate, channels); }

/* all of it read from ms on, against the sines; the largest error of those not at the very edges */
static double compare(capk_decoder *d, int rate, int channels, double from_ms, double gain, long *frames)
{
    static float out[1000 * 8];
    double worst = 0;
    long n = 0, edge = 40L * (rate > file.rate ? rate : file.rate) / file.rate;     /* where silence joins in */
    long total = (long)ceil(((double)file.frames / file.rate - from_ms / 1000) * rate - 1e-6);
    for (int got; (got = capk_decode_read(d, out, 777)) > 0; n += got)
        for (int i = 0; i < got; i++)
            for (int k = 0; k < channels; k++) {
                long at = n + i;
                if (at < edge || at > total - edge) continue;
                double s = from_ms / 1000 + (double)at / rate, l = wave(s, 0), r = wave(s, file.channels > 1);
                double want = gain * (channels == 1 ? (l + r) / 2 : k == 0 ? l : k == 1 ? r : 0);
                double e = fabs(out[i * channels + k] - want);
                if (e > worst) worst = e;
            }
    *frames = n;
    CHECK(capk_decode_read(d, out, 10) == 0, "reads on after the end");
    return worst;
}

static void test(const char *what, int src, int src_channels, int pcm, int rate, int channels, double hz, double gain, double allow)
{
    file.rate = src; file.channels = src_channels; file.pcm = pcm; file.frames = src * 2L + 321; file.hz = hz;
    capk_decoder *d = open_it(rate, channels);
    CHECK(d, "%s: does not open", what);
    if (!d) return;
    long n, want = (long)ceil((double)file.frames * rate / src - 1e-6);
    CHECK(llabs(capk_decode_about(d)->ms - file.frames * 1000 / src) <= 1 && !strcmp(capk_decode_about(d)->codec, "fake"), "%s: not described right", what);
    double e = compare(d, rate, channels, 0, gain, &n);
    CHECK(n == want, "%s: %ld frames, not %ld", what, n, want);
    CHECK(e < allow, "%s: off by %g", what, e);
    /* to a place, after the end, and back to the start */
    CHECK(!capk_decode_seek(d, 1234), "%s: no seek", what);
    e = compare(d, rate, channels, 1234, gain, &n);
    want = (long)ceil(((double)file.frames / src - 1.234) * rate - 1e-6);
    CHECK(labs(n - want) <= 2, "%s: %ld frames from 1234 ms, not %ld", what, n, want);
    /* the codec's times are in microseconds, and a frame is the closest it gets */
    double slack = 2 * M_PI * hz / src * 0.5;
    CHECK(e < allow + slack, "%s: off by %g after a seek", what, e);
    CHECK(!capk_decode_seek(d, 0), "%s: no seek", what);
    e = compare(d, rate, channels, 0, gain, &n);
    CHECK(e < allow, "%s: off by %g from the start again", what, e);
    capk_decode_seek(d, 99999999);
    float f[16];
    CHECK(capk_decode_read(d, f, 2) == 0, "%s: sound after the end", what);
    capk_decode_seek(d, 500);
    capk_decode_read(d, f, 1);                      /* closed with a buffer held */
    capk_decode_close(d);
}

int main(void)
{
    test("16 bits as they are", 48000, 2, 2, 48000, 2, 440, 1, 1.0 / 30000);
    test("floats as they are", 48000, 2, 4, 48000, 2, 440, 1, 1e-6);
    test("24 bits", 48000, 2, 21, 48000, 2, 440, 1, 1e-6);
    test("32 bits", 48000, 1, 22, 48000, 1, 440, 1, 1e-6);
    test("8 bits", 8000, 2, 3, 8000, 2, 440, 1, 0.02);
    test("44.1 to 48 kHz", 44100, 2, 4, 48000, 2, 1000, 1, 1e-4);
    test("44.1 to 48 kHz, high", 44100, 2, 4, 48000, 2, 17000, 1, 2e-4);
    test("96 to 48 kHz", 96000, 2, 4, 48000, 2, 5000, 1, 1e-4);
    test("192 to 44.1 kHz", 192000, 2, 4, 44100, 2, 5000, 1, 1e-4);
    test("8 to 48 kHz, mono to stereo", 8000, 1, 2, 48000, 2, 440, 1, 2e-4);
    test("stereo to mono", 44100, 2, 4, 48000, 1, 1000, 1, 1e-4);
    test("above what the new rate can hold", 96000, 2, 4, 48000, 2, 30000, 0, 2e-4);
    /* surround: the sides stay apart (right is -0.5 of left here, center is as left) */
    file.hz = 440; file.rate = 48000; file.channels = 6; file.pcm = 4; file.frames = 4000;
    capk_decoder *d = open_it(48000, 2);
    float out[4000 * 2];
    NEED(d && capk_decode_read(d, out, 4000) == 4000, "surround does not read");
    for (int i = 100, bad = 0; i < 4000 && !bad; i++) {
        double w = wave(i / 48000.0, 0), l = w * (1 + 0.7 + 0.7) / 2.4, r = w * (-0.5 + 0.7 - 0.35) / 2.4;
        bad = fabs(out[2 * i] - l) > 1e-5 || fabs(out[2 * i + 1] - r) > 1e-5;
        CHECK(!bad, "surround: frame %d is %g %g, not %g %g", i, out[2 * i], out[2 * i + 1], l, r);
    }
    capk_decode_close(d);
    /* HE-AAC: the track says half the rate and one channel, the codec knows better */
    file.said_rate = 22050; file.said_channels = 1;
    test("a rate that only the codec knows", 44100, 2, 4, 48000, 2, 1000, 1, 1e-4);
    file.said_rate = 24000;
    test("the same, as it is wanted", 48000, 2, 4, 48000, 2, 1000, 1, 1e-6);
    file.said_rate = file.said_channels = 0;
    /* a file that breaks off, and what is not one */
    file.breaks_at = 5;
    d = open_it(44100, 2);
    int n = 0, got;
    static float big[200 * 2];
    while ((got = capk_decode_read(d, big, 200)) > 0) n += got;
    CHECK(got == -1 && n > 3 * PACKET && n < 6 * PACKET * 44100 / 48000 + 200, "a broken file gives %d frames, then %d", n, got);
    file.breaks_at = 0;
    CHECK(!capk_decode_seek(d, 0) && capk_decode_read(d, big, 200) == 200, "it does not start again");
    capk_decode_close(d);
    file.frames = 0;
    CHECK(!open_it(48000, 2), "no file opens");
    CHECK(!capk_decode_open(-1, 48000, 2), "fd -1 opens");
    capk_decode_close(NULL);
    CHECK(live == 0, "%d objects left", live);
    int fd = open("/dev/null", O_RDONLY);
    CHECK(fd == 3, "a file was left open (%d)", fd);
    if (!fails) printf("ok   decode: rates, sample formats and channels right, seeks to the frame (%d checks)\n", checks);
    return fails != 0;
}
