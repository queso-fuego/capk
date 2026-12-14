/* capk audio: one AAudio output stream of interleaved floats, playing while the activity is
 * resumed. AAudio runs the callbacks on its own thread. After a device change (headphones
 * unplugged, say) the error callback asks the main thread, through a pipe on its ALooper, to
 * close and reopen the stream: a stream must not be closed from its own callback. */
#include "capk.h"
#include <aaudio/AAudio.h>
#include <android/looper.h>
#include <fcntl.h>
#include <unistd.h>

#define LOOPER_ID_AUDIO 3

static AAudioStream *stream;
/* set on the main thread only while no stream exists; read by the data callback */
static capk_audio_fill *fill_fn;
static void *fill_user;
static int channels, rate;
static int wanted;                  /* between capk_audio_start and capk_audio_stop */
static int resumed;
static int reopen_pipe[2] = {-1, -1};
/* latency tuning, owned by the data callback once the stream is open */
static int32_t xruns, grow_step;

static aaudio_data_callback_result_t on_data(AAudioStream *s, void *user, void *data,
                                             int32_t frames)
{
    (void)user;
    /* The buffer starts at one burst and grows by an eighth of one after each underrun. Two
     * bursts would be safe everywhere but cost latency where the burst is not the mixer's
     * period: Waydroid's mixer takes 1024 frames, a burst is 960, and 1080 is enough. */
    int32_t x = AAudioStream_getXRunCount(s);
    if (x > xruns) {
        xruns = x;
        int32_t size = AAudioStream_getBufferSizeInFrames(s) + grow_step;
        if (size <= AAudioStream_getBufferCapacityInFrames(s))
            AAudioStream_setBufferSizeInFrames(s, size);
    }
    fill_fn(fill_user, data, frames, channels, rate);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void on_error(AAudioStream *s, void *user, aaudio_result_t err)
{
    (void)s; (void)user; (void)err;
    char x = 1;
    ssize_t r = write(reopen_pipe[1], &x, 1);       /* full pipe: a reopen is pending anyway */
    (void)r;
}

static void close_stream(void)
{
    if (!stream) return;
    AAudioStream_close(stream);         /* waits for a running callback to return */
    stream = NULL;
}

static int open_stream(int want_channels)
{
    AAudioStreamBuilder *b;
    aaudio_result_t r = AAudio_createStreamBuilder(&b);
    if (r != AAUDIO_OK) { LOGE("audio: builder: %s", AAudio_convertResultToText(r)); return -1; }
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, want_channels);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_MUSIC);
    AAudioStreamBuilder_setDataCallback(b, on_data, NULL);
    AAudioStreamBuilder_setErrorCallback(b, on_error, NULL);
    r = AAudioStreamBuilder_openStream(b, &stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        LOGE("audio: open: %s", AAudio_convertResultToText(r));
        stream = NULL;
        return -1;
    }
    if (AAudioStream_getFormat(stream) != AAUDIO_FORMAT_PCM_FLOAT ||
        AAudioStream_getChannelCount(stream) != want_channels) {
        LOGE("audio: no float stream with %d channels", want_channels);
        close_stream();
        return -1;
    }
    channels = want_channels;
    rate = AAudioStream_getSampleRate(stream);
    int burst = AAudioStream_getFramesPerBurst(stream);
    xruns = AAudioStream_getXRunCount(stream);
    grow_step = burst >= 8 ? burst / 8 : 1;
    if (burst > 0) AAudioStream_setBufferSizeInFrames(stream, burst);
    LOGI("audio: %d Hz, %d channels, burst %d, buffer %d frames, %s", rate, channels, burst,
         AAudioStream_getBufferSizeInFrames(stream),
         AAudioStream_getPerformanceMode(stream) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY
             ? "low latency" : "normal latency");
    return 0;
}

static void apply(void)
{
    if (!stream) return;
    if (!(wanted && resumed) && AAudioStream_getState(stream) == AAUDIO_STREAM_STATE_STARTED)
        LOGI("audio: stopping, buffer %d frames after %d underruns",
             AAudioStream_getBufferSizeInFrames(stream), AAudioStream_getXRunCount(stream));
    aaudio_result_t r = wanted && resumed ? AAudioStream_requestStart(stream)
                                          : AAudioStream_requestStop(stream);
    if (r != AAUDIO_OK) LOGE("audio: start/stop: %s", AAudio_convertResultToText(r));
}

static void on_lifecycle(int is_resumed)
{
    resumed = is_resumed;
    apply();
}

static int on_reopen_fd(int fd, int events, void *data)
{
    (void)events; (void)data;
    char buf[16];
    while (read(fd, buf, sizeof buf) > 0) {}
    if (!wanted || !stream) return 1;
    int ch = channels;
    LOGI("audio: stream error, reopening");
    close_stream();
    if (open_stream(ch) == 0) apply();
    return 1;
}

int capk_audio_start(capk_app *a, int ch, capk_audio_fill *fill, void *user)
{
    capk_audio_stop(a);
    if (reopen_pipe[0] < 0) {
        if (pipe(reopen_pipe) != 0) return -1;
        for (int i = 0; i < 2; i++) {
            fcntl(reopen_pipe[i], F_SETFL, fcntl(reopen_pipe[i], F_GETFL) | O_NONBLOCK);
            fcntl(reopen_pipe[i], F_SETFD, FD_CLOEXEC);
        }
        ALooper_addFd(ALooper_forThread(), reopen_pipe[0], LOOPER_ID_AUDIO, ALOOPER_EVENT_INPUT,
                      on_reopen_fd, NULL);
    }
    fill_fn = fill;
    fill_user = user;
    capk__on_lifecycle(on_lifecycle);
    resumed = a->resumed;
    if (open_stream(ch) != 0) return -1;
    wanted = 1;
    apply();
    return rate;
}

void capk_audio_stop(capk_app *a)
{
    (void)a;
    wanted = 0;
    close_stream();
}
