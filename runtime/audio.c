/* capk audio: an AAudio output stream (capk_audio_start) and an input stream
 * (capk_audio_record), each of interleaved floats, running while the activity is resumed; the
 * output also in the background, if capk_media says so, and the input if capk_record_background does.
 * AAudio runs the callbacks on its own thread. After a device change (headphones unplugged,
 * say) the error callback asks the main thread, through a pipe on its ALooper, to close and
 * reopen the stream: a stream must not be closed from its own callback. */
#include "capk.h"
#include <aaudio/AAudio.h>
#include <android/looper.h>
#include <fcntl.h>
#include <unistd.h>

#define LOOPER_ID_AUDIO 3
#define MIC "android.permission.RECORD_AUDIO"

/* one stream: playing (fill) or recording (take) */
typedef struct {
    const char *name;               /* in the log: "audio" or "record" */
    aaudio_direction_t direction;
    AAudioStream *stream;
    /* set on the main thread only while no stream exists; read by the data callback */
    capk_audio_fill *fill;
    capk_audio_take *take;
    void *user;
    int channels, rate;
    int wanted;                     /* between the start and the stop */
    /* output latency tuning, owned by the data callback once the stream is open */
    int32_t xruns, grow_step;       /* grow_step 0: it stays as it is */
} line;

static line out = { .name = "audio", .direction = AAUDIO_DIRECTION_OUTPUT };
static line in = { .name = "record", .direction = AAUDIO_DIRECTION_INPUT };
static capk_app *app;
static int resumed;
static int relaxed;                 /* capk_audio_relaxed: without low latency */
static int reopen_pipe[2] = {-1, -1};

static aaudio_data_callback_result_t on_data(AAudioStream *s, void *user, void *data,
                                             int32_t frames)
{
    line *l = user;
    if (l->take) {
        l->take(l->user, data, frames, l->channels, l->rate);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    /* The buffer starts at one burst and grows by an eighth of one after each underrun. Two
     * bursts would be safe everywhere but cost latency where the burst is not the mixer's
     * period: Waydroid's mixer takes 1024 frames, a burst is 960, and 1080 is enough. */
    int32_t x = AAudioStream_getXRunCount(s);
    if (x > l->xruns && l->grow_step) {
        l->xruns = x;
        int32_t size = AAudioStream_getBufferSizeInFrames(s) + l->grow_step;
        if (size <= AAudioStream_getBufferCapacityInFrames(s))
            AAudioStream_setBufferSizeInFrames(s, size);
    }
    l->fill(l->user, data, frames, l->channels, l->rate);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void on_error(AAudioStream *s, void *user, aaudio_result_t err)
{
    (void)s; (void)err;
    char x = (char)(user == &in);
    ssize_t r = write(reopen_pipe[1], &x, 1);       /* full pipe: a reopen is pending anyway */
    (void)r;
}

static void close_stream(line *l)
{
    if (!l->stream) return;
    AAudioStream_close(l->stream);      /* waits for a running callback to return */
    l->stream = NULL;
}

static aaudio_result_t try_open(line *l, int channels, aaudio_input_preset_t preset)
{
    AAudioStreamBuilder *b;
    aaudio_result_t r = AAudio_createStreamBuilder(&b);
    if (r != AAUDIO_OK) return r;
    AAudioStreamBuilder_setDirection(b, l->direction);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, channels);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, relaxed ? AAUDIO_PERFORMANCE_MODE_NONE
                                                       : AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    if (l->direction == AAUDIO_DIRECTION_OUTPUT) {
        AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
        AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_MUSIC);
    } else if (preset) {
        AAudioStreamBuilder_setInputPreset(b, preset);
    }
    AAudioStreamBuilder_setDataCallback(b, on_data, l);
    AAudioStreamBuilder_setErrorCallback(b, on_error, l);
    r = AAudioStreamBuilder_openStream(b, &l->stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) l->stream = NULL;
    return r;
}

static int open_stream(line *l, int channels)
{
    /* recording: VOICE_PERFORMANCE is the input meant for live performance, with low
       latency; a device that lacks it gets the default input */
    int live = l->direction == AAUDIO_DIRECTION_INPUT && !relaxed;
    aaudio_result_t r = try_open(l, channels, live ? AAUDIO_INPUT_PRESET_VOICE_PERFORMANCE
                                : l->direction != AAUDIO_DIRECTION_INPUT ? 0
                                : capk__audio_camera ? AAUDIO_INPUT_PRESET_CAMCORDER : AAUDIO_INPUT_PRESET_GENERIC);
    if (r != AAUDIO_OK && live) {
        LOGI("record: no VOICE_PERFORMANCE input (%s), the default instead",
             AAudio_convertResultToText(r));
        r = try_open(l, channels, 0);
    }
    if (r != AAUDIO_OK) {
        LOGE("%s: open: %s", l->name, AAudio_convertResultToText(r));
        return -1;
    }
    if (AAudioStream_getFormat(l->stream) != AAUDIO_FORMAT_PCM_FLOAT ||
        AAudioStream_getChannelCount(l->stream) != channels) {
        LOGE("%s: no float stream with %d channels", l->name, channels);
        close_stream(l);
        return -1;
    }
    l->channels = channels;
    l->rate = AAudioStream_getSampleRate(l->stream);
    int burst = AAudioStream_getFramesPerBurst(l->stream);
    if (l->direction == AAUDIO_DIRECTION_OUTPUT) {
        l->xruns = AAudioStream_getXRunCount(l->stream);
        l->grow_step = relaxed ? 0 : burst >= 8 ? burst / 8 : 1;
        if (burst > 0 && !relaxed) AAudioStream_setBufferSizeInFrames(l->stream, burst);
    }
    LOGI("%s: %d Hz, %d channels, burst %d, buffer %d frames, %s", l->name, l->rate, channels,
         burst, AAudioStream_getBufferSizeInFrames(l->stream),
         AAudioStream_getPerformanceMode(l->stream) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY
             ? "low latency" : "normal latency");
    return 0;
}

/* start or stop the stream as the activity and the app want it */
static void apply(line *l)
{
    if (!l->stream) return;
    int run = l->wanted && (resumed || (l == &out ? capk__background : capk__recording));
    aaudio_stream_state_t st = AAudioStream_getState(l->stream);
    if (run && (st == AAUDIO_STREAM_STATE_STARTING || st == AAUDIO_STREAM_STATE_STARTED)) return;
    if (!run && st == AAUDIO_STREAM_STATE_STARTED)
        LOGI("%s: stopping, buffer %d frames after %d %s", l->name,
             AAudioStream_getBufferSizeInFrames(l->stream), AAudioStream_getXRunCount(l->stream),
             l->direction == AAUDIO_DIRECTION_OUTPUT ? "underruns" : "overruns");
    aaudio_result_t r = run ? AAudioStream_requestStart(l->stream)
                            : AAudioStream_requestStop(l->stream);
    if (r != AAUDIO_OK) LOGE("%s: start/stop: %s", l->name, AAudio_convertResultToText(r));
}

static void on_lifecycle(int is_resumed)
{
    resumed = is_resumed;
    /* the permission dialog pauses the activity: back from it, the answer may be yes */
    if (resumed && in.wanted && !in.stream && capk_permission(app, MIC, 0))
        open_stream(&in, in.channels);
    apply(&out);
    apply(&in);
}

static int on_reopen_fd(int fd, int events, void *data)
{
    (void)events; (void)data;
    char buf[16];
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0)
        for (ssize_t i = 0; i < n; i++) {
            line *l = buf[i] ? &in : &out;
            if (!l->wanted || !l->stream) continue;
            LOGI("%s: stream error, reopening", l->name);
            close_stream(l);
            if (open_stream(l, l->channels) == 0) apply(l);
        }
    return 1;
}

static int setup(capk_app *a)
{
    app = a;
    if (reopen_pipe[0] < 0) {
        if (pipe(reopen_pipe) != 0) return -1;
        for (int i = 0; i < 2; i++) {
            fcntl(reopen_pipe[i], F_SETFL, fcntl(reopen_pipe[i], F_GETFL) | O_NONBLOCK);
            fcntl(reopen_pipe[i], F_SETFD, FD_CLOEXEC);
        }
        ALooper_addFd(ALooper_forThread(), reopen_pipe[0], LOOPER_ID_AUDIO, ALOOPER_EVENT_INPUT,
                      on_reopen_fd, NULL);
    }
    capk_on_lifecycle(on_lifecycle);
    resumed = a->resumed;
    return 0;
}

void capk_audio_relaxed(int on) { relaxed = on; }

int capk__audio_camera;             /* the input opened next is for a camera's sound */

int64_t capk__audio_in_ns(int frames)
{
    int64_t frame, ns, read = AAudioStream_getFramesRead(in.stream);
    if (AAudioStream_getTimestamp(in.stream, CLOCK_MONOTONIC, &frame, &ns) == AAUDIO_OK)
        return ns + (read - frame) * 1000000000 / in.rate;
    return capk_now_ns() - (int64_t)frames * 1000000000 / in.rate;      /* not known yet */
}

int capk_audio_start(capk_app *a, int channels, capk_audio_fill *fill, void *user)
{
    capk_audio_stop(a);
    if (setup(a)) return -1;
    out.fill = fill;
    out.user = user;
    if (open_stream(&out, channels) != 0) return -1;
    out.wanted = 1;
    apply(&out);
    return out.rate;
}

int capk_audio_latency(void)
{
    int64_t frame, ns;
    if (!out.stream || AAudioStream_getTimestamp(out.stream, CLOCK_MONOTONIC, &frame, &ns) != AAUDIO_OK) return 0;
    double gone = (double)(capk_now_ns() - ns) / 1e6;      /* since that frame was heard */
    double ms = (double)(AAudioStream_getFramesWritten(out.stream) - frame) * 1000 / out.rate - gone;
    return ms > 0 && ms < 2000 ? (int)ms : 0;
}

void capk_audio_stop(capk_app *a)
{
    (void)a;
    out.wanted = 0;
    close_stream(&out);
}

int capk_audio_record(capk_app *a, int channels, capk_audio_take *take, void *user)
{
    capk_audio_record_stop(a);
    if (setup(a)) return -1;
    in.take = take;
    in.user = user;
    in.channels = channels;
    in.wanted = 1;
    if (!capk_permission(a, MIC, 1)) {
        LOGI("record: waiting for the RECORD_AUDIO permission");
        return 0;
    }
    if (open_stream(&in, channels) != 0) {
        in.wanted = 0;
        return -1;
    }
    apply(&in);
    return in.rate;
}

void capk_audio_record_stop(capk_app *a)
{
    (void)a;
    in.wanted = 0;
    close_stream(&in);
}
