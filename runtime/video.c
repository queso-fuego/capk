/* capk video: a file's pictures, through Android's extractor and codec, drawn by the GPU.
 *
 * The codec draws into an AImageReader's window. Each picture is then an AHardwareBuffer, which the
 * GPU samples where it is, through an EGLImage: nothing is copied, and no Java is needed, as it
 * would be for a SurfaceTexture.
 *
 * A thread per video owns the extractor and the codec, and is told what to do through a pipe, which
 * is closed to end it. It keeps at most AHEAD pictures in the reader that the main thread has not
 * given back, so the codec never waits for the app. The main thread takes the pictures out, draws
 * them, and gives them back. The time that a picture carries says which seek it comes from: see
 * stamp. */
#include "capk.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/native_window.h>
#include <errno.h>
#include <fcntl.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PUT(p, v) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define GET(p) __atomic_load_n(p, __ATOMIC_ACQUIRE)
#define AHEAD 4                         /* pictures decoded before their time */
#define GIVE_UP 5000000000              /* ns that a codec may take for nothing */

/* A picture's time in the reader: in ns, as Android has it, though videos count in us. The last
   three digits are free, and hold the number of the seek that it comes from. */
static int64_t stamp(int64_t us, int turn) { return us * 1000 + turn % 1000; }

/* ------------------------------------------------------------------ the file and its codec */

typedef struct {
    AMediaExtractor *ex;
    AMediaFormat *format;
    AMediaCodec *codec;
    ANativeWindow *window;              /* the codec's */
    char mime[40];
    int fed, ended;                     /* the codec has the last input; gave the last output */
    int begun, seen;                    /* it was fed; it gave something back */
    int64_t stuck;                      /* when it last gave anything */
} source;

static int get(AMediaFormat *f, const char *key)
{
    int32_t v;
    return AMediaFormat_getInt32(f, key, &v) ? v : 0;
}

/* the first video track, and what it is: 0, or -1. Closes fd. */
static int source_open(source *s, int fd, capk_video_info *info)
{
    off_t size = fd < 0 ? -1 : lseek(fd, 0, SEEK_END);
    memset(s, 0, sizeof *s);
    memset(info, 0, sizeof *info);
    s->ex = size > 0 ? AMediaExtractor_new() : NULL;
    int ok = s->ex && AMediaExtractor_setDataSourceFd(s->ex, fd, 0, size) == AMEDIA_OK;
    if (fd >= 0) close(fd);
    for (size_t i = 0, n = ok ? AMediaExtractor_getTrackCount(s->ex) : 0; i < n; i++) {
        AMediaFormat *f = AMediaExtractor_getTrackFormat(s->ex, i);
        const char *mime;
        if (f && AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &mime)) {
            if (!strncmp(mime, "audio/", 6)) info->sound = 1;
            if (!strncmp(mime, "video/", 6) && !s->format && AMediaExtractor_selectTrack(s->ex, i) == AMEDIA_OK) {
                snprintf(s->mime, sizeof s->mime, "%s", mime);
                s->format = f;
                continue;
            }
        }
        if (f) AMediaFormat_delete(f);
    }
    AMediaFormat *f = s->format;
    if (!f) { LOGE("video: %s", ok ? "no video in the file" : "not a video file"); return -1; }
    int64_t us;
    int w = get(f, AMEDIAFORMAT_KEY_WIDTH), h = get(f, AMEDIAFORMAT_KEY_HEIGHT);
    int pw = get(f, AMEDIAFORMAT_KEY_SAR_WIDTH), ph = get(f, AMEDIAFORMAT_KEY_SAR_HEIGHT);
    int dw = get(f, AMEDIAFORMAT_KEY_DISPLAY_WIDTH), dh = get(f, AMEDIAFORMAT_KEY_DISPLAY_HEIGHT);
    if (w <= 0 || h <= 0) { LOGE("video: no size"); return -1; }
    if (pw > 0 && ph > 0) w = (int)(((int64_t)w * pw + ph / 2) / ph);
    else if (dw > 0 && dh > 0) w = (int)(((int64_t)h * dw + dh / 2) / dh);
    if (w <= 0) w = 1;
    snprintf(info->codec, sizeof info->codec, "%s", s->mime + 6);
    info->turn = ((get(f, AMEDIAFORMAT_KEY_ROTATION) / 90 * 90) % 360 + 360) % 360;
    info->w = info->turn % 180 ? h : w;
    info->h = info->turn % 180 ? w : h;
    info->fps = get(f, AMEDIAFORMAT_KEY_FRAME_RATE);
    if (AMediaFormat_getInt64(f, AMEDIAFORMAT_KEY_DURATION, &us) && us > 0) info->ms = us / 1000;
    return 0;
}

static int source_start(source *s, ANativeWindow *window)
{
    enum { PQ = 6, HLG = 7, SDR = 3 };          /* Android's COLOR_TRANSFER_* */
    int transfer = get(s->format, AMEDIAFORMAT_KEY_COLOR_TRANSFER);
    s->window = window;
    /* an HDR video's colors, for a screen drawn without HDR: the codec turns them, where it can */
    if (transfer == PQ || transfer == HLG) AMediaFormat_setInt32(s->format, "color-transfer-request", SDR);
    AMediaFormat_setInt32(s->format, "allow-frame-drop", 0);
    s->codec = AMediaCodec_createDecoderByType(s->mime);
    if (!s->codec && !strcmp(s->mime, "video/dolby-vision")) {  /* most of those are HEVC with more to it */
        snprintf(s->mime, sizeof s->mime, "video/hevc");
        AMediaFormat_setString(s->format, AMEDIAFORMAT_KEY_MIME, s->mime);
        s->codec = AMediaCodec_createDecoderByType(s->mime);
    }
    if (!s->codec || AMediaCodec_configure(s->codec, s->format, window, NULL, 0) != AMEDIA_OK ||
        AMediaCodec_start(s->codec) != AMEDIA_OK) {
        LOGE("video: no codec for %s", s->mime);
        return -1;
    }
    s->fed = s->ended = s->begun = s->seen = 0;
    s->stuck = capk_now_ns();
    return 0;
}

static void source_stop(source *s)
{
    if (s->codec) { AMediaCodec_stop(s->codec); AMediaCodec_delete(s->codec); }
    s->codec = NULL;
}

static void source_close(source *s)
{
    source_stop(s);
    if (s->format) AMediaFormat_delete(s->format);
    if (s->ex) AMediaExtractor_delete(s->ex);
    memset(s, 0, sizeof *s);
}

static int source_seek(source *s, int64_t us)
{
    if (AMediaExtractor_seekTo(s->ex, us, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC) != AMEDIA_OK) return -1;
    if (s->begun && !s->seen) {                 /* a flush now would lose the codec its setup: start over */
        source_stop(s);
        return source_start(s, s->window);
    }
    if (s->begun && AMediaCodec_flush(s->codec) != AMEDIA_OK) return -1;
    s->fed = s->ended = 0;
    s->stuck = capk_now_ns();
    return 0;
}

/* Feed the codec, and wait up to 10 ms for a picture: its index, and its time in *us. -1: none
   yet, or s->ended; -2: it failed. A last picture comes with s->ended set. */
static ssize_t source_next(source *s, int64_t *us)
{
    while (!s->fed) {
        ssize_t i = AMediaCodec_dequeueInputBuffer(s->codec, 0);
        if (i < 0) break;
        size_t room = 0;
        uint8_t *buf = AMediaCodec_getInputBuffer(s->codec, (size_t)i, &room);
        ssize_t n = buf ? AMediaExtractor_readSampleData(s->ex, buf, room) : -1;
        int64_t t = n < 0 ? 0 : AMediaExtractor_getSampleTime(s->ex);
        s->fed = n < 0;
        s->begun = 1;
        AMediaCodec_queueInputBuffer(s->codec, (size_t)i, 0, n < 0 ? 0 : (size_t)n, (uint64_t)(t < 0 ? 0 : t),
                                     s->fed ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
        if (!s->fed) AMediaExtractor_advance(s->ex);
    }
    AMediaCodecBufferInfo b;
    ssize_t i = AMediaCodec_dequeueOutputBuffer(s->codec, &b, 10000);
    if (i == AMEDIACODEC_INFO_TRY_AGAIN_LATER && capk_now_ns() - s->stuck < GIVE_UP) return -1;
    if (i < 0 && i != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED && i != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
        LOGE("video: the %s codec stopped: %d", s->mime, (int)i);
        return -2;
    }
    s->seen = 1;
    s->stuck = capk_now_ns();
    if (i < 0) return -1;
    if (b.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) {
        s->ended = 1;
        if (b.size <= 0) { AMediaCodec_releaseOutputBuffer(s->codec, (size_t)i, false); return -1; }
    }
    *us = b.presentationTimeUs < 0 ? 0 : b.presentationTimeUs;
    return i;
}

/* ------------------------------------------------------------------ a video's thread */

typedef struct { AImage *img; int64_t us; } picture;
/* to the thread: to go to to_us, or (seek 0) that a picture was given back */
typedef struct { int seek, exact; int64_t to_us; } request;

struct capk_video {
    capk_app *app;
    capk_video_fn *fn;
    void *user;
    capk_video_info info;               /* the thread's until it tells READY */
    int fd;
    AImageReader *reader;               /* the thread makes it; the main thread ends it */
    AImageReader_ImageListener listener;
    int posted;                         /* on_image is on its way; atomic */

    int pipe[2];                        /* requests */
    int out;                            /* pictures in the reader, or with the main thread; atomic */
    int ended;                          /* the seek of which the last picture is out; atomic */

    /* the thread's */
    source src;
    int turn;                           /* the seek that it is at */
    int64_t until;                      /* pictures before this are not shown, except the last of them; -1 */
    ssize_t held;                       /* that one so far, or -1 */
    int64_t held_us;

    /* the main thread's */
    int closed, failed, ready;
    int heard;                          /* the seek that fn was last told the first picture of */
    int seek;                           /* counts them, from 1 on */
    picture next[AHEAD + 1];            /* taken from the reader, in order */
    int nnext;
    AImage *now;                        /* drawn */
    int now_seek;
    int drawn, skipped;                 /* pictures, for the log */
};

typedef struct { capk_video *v; int what; } news;

static void on_news(void *data)
{
    news n = *(news *)data;
    free(data);
    if (n.v->closed) return;
    if (n.what == CAPK_VIDEO_READY) n.v->ready = 1;
    if (n.what == CAPK_VIDEO_FAILED) n.v->failed = 1;
    n.v->fn(n.v->app, n.v->user, n.what);
}

static void tell(capk_video *v, int what)
{
    news *n = malloc(sizeof *n);
    if (n) { *n = (news){ v, what }; if (capk_post(on_news, n)) free(n); }
}

static void show(capk_video *v, ssize_t i, int64_t us)
{
    __atomic_add_fetch(&v->out, 1, __ATOMIC_ACQ_REL);
    AMediaCodec_releaseOutputBufferAtTime(v->src.codec, (size_t)i, stamp(us, v->turn));
}

static void drop_held(capk_video *v, int shown)
{
    if (v->held < 0) return;
    if (shown) show(v, v->held, v->held_us);
    else AMediaCodec_releaseOutputBuffer(v->src.codec, (size_t)v->held, false);
    v->held = -1;
}

/* the next picture from the codec into the reader: 0, or -1 */
static int step(capk_video *v)
{
    int64_t us;
    ssize_t i = source_next(&v->src, &us);
    if (i == -2) return -1;
    if (i >= 0 && v->until >= 0 && us <= v->until) {
        drop_held(v, 0);
        v->held = i;
        v->held_us = us;
    } else if (i >= 0) {
        drop_held(v, 1);
        v->until = -1;
        show(v, i, us);
    }
    if (v->src.ended) {
        drop_held(v, 1);
        PUT(&v->ended, v->turn);
    }
    return 0;
}

static void on_image(void *data);
static void on_listen(void *data, AImageReader *r)      /* on a thread of the reader's */
{
    capk_video *v = data;
    (void)r;
    if (!__atomic_exchange_n(&v->posted, 1, __ATOMIC_ACQ_REL) && capk_post(on_image, v))
        __atomic_store_n(&v->posted, 0, __ATOMIC_RELEASE);
}

static int begin(capk_video *v)
{
    ANativeWindow *w;
    int fd = v->fd;
    v->fd = -1;
    if (source_open(&v->src, fd, &v->info)) return -1;
    /* one to draw, those ahead, the one a seek ends with, and one that is being taken */
    if (AImageReader_newWithUsage(get(v->src.format, AMEDIAFORMAT_KEY_WIDTH), get(v->src.format, AMEDIAFORMAT_KEY_HEIGHT),
                                  AIMAGE_FORMAT_PRIVATE, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, AHEAD + 4, &v->reader)
        != AMEDIA_OK || AImageReader_getWindow(v->reader, &w) != AMEDIA_OK) {
        LOGE("video: no AImageReader");
        return -1;
    }
    v->listener = (AImageReader_ImageListener){ v, on_listen };
    AImageReader_setImageListener(v->reader, &v->listener);
    if (source_start(&v->src, w)) return -1;
    const capk_video_info *f = &v->info;
    LOGI("video: %s, %dx%d, turned %d, %d fps, %lld ms%s", f->codec, f->w, f->h, f->turn, f->fps, (long long)f->ms,
         f->sound ? ", with sound" : "");
    tell(v, CAPK_VIDEO_READY);
    return 0;
}

static void work(void *data)
{
    capk_video *v = data;
    int bad = begin(v);
    if (bad) tell(v, CAPK_VIDEO_FAILED);
    for (;;) {
        int idle = bad || !v->turn || GET(&v->out) >= AHEAD || v->ended == v->turn;
        struct pollfd p = { v->pipe[0], POLLIN, 0 };
        if (poll(&p, 1, idle ? -1 : 0) < 0 && errno != EINTR) break;
        request r, q = { 0, 0, 0 };
        ssize_t n;
        while ((n = read(v->pipe[0], &r, sizeof r)) == (ssize_t)sizeof r) if (r.seek) q = r;    /* the last one counts */
        if (!n) break;                          /* closed */
        if (bad || (idle && !q.seek)) continue;
        if (q.seek) {
            v->held = -1;                       /* the flush takes it back */
            v->turn = q.seek;
            v->until = q.exact && q.to_us > 0 ? q.to_us : -1;
            if (q.to_us > 0 || v->src.begun) bad = source_seek(&v->src, q.to_us) != 0;
        } else {
            bad = step(v) != 0;
        }
        if (bad) tell(v, CAPK_VIDEO_FAILED);
    }
    source_close(&v->src);
}

/* ------------------------------------------------------------------ the main thread */

#define EXTERNAL 0x8D65                 /* GL_TEXTURE_EXTERNAL_OES */
typedef void *ext_image;
static struct {
    void *(*client_buffer)(const AHardwareBuffer *);
    ext_image (*create)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
    EGLBoolean (*destroy)(EGLDisplay, ext_image);
    void (*texture)(GLenum, ext_image);
    EGLSync (*sync)(EGLDisplay, EGLenum, const EGLint *);
    EGLBoolean (*unsync)(EGLDisplay, EGLSync);
    EGLint (*fence)(EGLDisplay, EGLSync);
} ext;

static int load_ext(void)               /* what EGL has for Android only */
{
    static int state;
    static const char *const names[] = { "eglGetNativeClientBufferANDROID", "eglCreateImageKHR", "eglDestroyImageKHR",
        "glEGLImageTargetTexture2DOES", "eglCreateSyncKHR", "eglDestroySyncKHR", "eglDupNativeFenceFDANDROID" };
    void *const to[] = { &ext.client_buffer, &ext.create, &ext.destroy, &ext.texture, &ext.sync, &ext.unsync, &ext.fence };
    if (state) return state > 0 ? 0 : -1;
    state = 1;
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        __eglMustCastToProperFunctionPointerType p = eglGetProcAddress(names[i]);
        memcpy(to[i], &p, sizeof p);
        if (!p) LOGE("video: no %s", names[i]);
        if (!p && i < 4) state = -1;            /* it does without the others */
    }
    return state > 0 ? 0 : -1;
}

/* one program and one texture for all videos, in the context that GL has now */
static GLuint prog, vao, tex;
static GLint u_box, u_turn, u_crop;
static int in_context, prog_failed;
static const AImage *bound;             /* what tex shows */

static const char vs[] =
    "#version 300 es\n"
    "uniform vec4 box;\n"               /* left, top, right, bottom */
    "uniform vec4 turn;\n"
    "out highp vec2 at;\n"              /* in the picture as the file has it, 0..1 */
    "void main() {\n"
    "    vec2 p = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "    vec2 q = p - 0.5;\n"
    "    at = 0.5 + vec2(dot(turn.xy, q), dot(turn.zw, q));\n"
    "    gl_Position = vec4(mix(box.xy, box.zw, p), 0.0, 1.0);\n"
    "}\n";
static const char fs[] =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "in vec2 at;\n"
    "uniform vec4 crop;\n"              /* what of the buffer is picture, in pixels; 0: all */
    "uniform samplerExternalOES pic;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "    vec2 size = vec2(textureSize(pic, 0));\n"
    "    vec4 c = crop.z > 0.0 ? crop : vec4(0.0, 0.0, size);\n"
    "    vec2 p = clamp(mix(c.xy, c.zw, at), c.xy + 0.5, c.zw - 0.5);\n"
    "    color = vec4(texture(pic, p / size).rgb, 1.0);\n"
    "}\n";

static int gl_ready(void)
{
    if (load_ext()) return 0;
    if (in_context != capk__gl_context) {
        in_context = capk__gl_context;
        prog = vao = tex = 0;
        prog_failed = 0;
        bound = NULL;
    }
    if (prog || prog_failed) return prog != 0;
    prog = capk_gl_program(vs, fs);
    if (!prog) { prog_failed = 1; return 0; }
    u_box = glGetUniformLocation(prog, "box");
    u_turn = glGetUniformLocation(prog, "turn");
    u_crop = glGetUniformLocation(prog, "crop");
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, "pic"), 0);
    glGenVertexArrays(1, &vao);
    glGenTextures(1, &tex);
    glBindTexture(EXTERNAL, tex);
    glTexParameteri(EXTERNAL, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(EXTERNAL, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(EXTERNAL, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(EXTERNAL, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return 1;
}

/* the picture as tex's: 0, or -1 */
static int bind(const AImage *img)
{
    glBindTexture(EXTERNAL, tex);
    if (bound == img) return 0;
    static const EGLint keep[] = { 0x30D2, EGL_TRUE, EGL_NONE };        /* EGL_IMAGE_PRESERVED_KHR */
    EGLDisplay d = eglGetCurrentDisplay();
    AHardwareBuffer *b;
    if (AImage_getHardwareBuffer(img, &b) != AMEDIA_OK) return -1;
    ext_image e = ext.create(d, EGL_NO_CONTEXT, 0x3140 /* EGL_NATIVE_BUFFER_ANDROID */, ext.client_buffer(b), keep);
    if (!e) { LOGE("video: eglCreateImageKHR failed: 0x%x", eglGetError()); return -1; }
    ext.texture(EXTERNAL, e);
    ext.destroy(d, e);                          /* the texture keeps what it needs */
    bound = img;
    return 0;
}

/* a file that says when the GPU is done with all it was told so far, or -1: it is */
static int gpu_fence(void)
{
    EGLDisplay d = eglGetCurrentDisplay();
    if (eglGetCurrentContext() == EGL_NO_CONTEXT) return -1;
    EGLSync s = ext.sync && ext.unsync && ext.fence ? ext.sync(d, 0x3144 /* EGL_SYNC_NATIVE_FENCE_ANDROID */, NULL) : NULL;
    if (!s) { glFinish(); return -1; }
    glFlush();
    int fd = ext.fence(d, s);
    ext.unsync(d, s);
    return fd;
}

static void ask(capk_video *v, request r)
{
    /* only a pipe with thousands of requests is full: the thread will see the number of pictures */
    if (write(v->pipe[1], &r, sizeof r) != (ssize_t)sizeof r && r.seek) LOGE("video: a seek is lost");
}

static void give_back(capk_video *v, AImage *img, int drawn)
{
    if (bound == img) bound = NULL;
    if (drawn) AImage_deleteAsync(img, gpu_fence());
    else AImage_delete(img);
    __atomic_sub_fetch(&v->out, 1, __ATOMIC_ACQ_REL);
    ask(v, (request){ 0, 0, 0 });
}

/* what is new in the reader into next; what an earlier seek left there goes back */
static void take(capk_video *v)
{
    AImage *img;
    while (v->reader && v->nnext <= AHEAD && AImageReader_acquireNextImage(v->reader, &img) == AMEDIA_OK && img) {
        int64_t t = -1;
        AImage_getTimestamp(img, &t);
        if (t % 1000 == v->seek % 1000) v->next[v->nnext++] = (picture){ img, t / 1000 };
        else give_back(v, img, 0);
    }
}

static void on_image(void *data)
{
    capk_video *v = data;
    __atomic_store_n(&v->posted, 0, __ATOMIC_RELEASE);
    if (v->closed) return;
    take(v);
    if (v->heard == v->seek || (!v->nnext && v->now_seek != v->seek)) return;
    v->heard = v->seek;
    v->fn(v->app, v->user, CAPK_VIDEO_FRAME);
}

/* how often pictures come, for the display to suit */
static void rate(capk_app *a, int fps)
{
    static ANativeWindow *window;
    static int told;
    if (!a->window || (window == a->window && told == fps)) return;
    window = a->window;
    told = fps;
    ANativeWindow_setFrameRate(window, (float)fps, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
}

int capk_video_draw(capk_video *v, capk_box b, int64_t us)
{
    if (!v || !v->ready || !gl_ready()) return 0;
    take(v);
    int k = -1;
    while (k + 1 < v->nnext && v->next[k + 1].us <= us) k++;
    if (k < 0 && v->nnext && v->now_seek != v->seek) k = 0;     /* the first is better than the old one */
    if (k >= 0) {
        for (int i = 0; i < k; i++) give_back(v, v->next[i].img, 0);
        v->skipped += k;
        v->drawn++;
        if (v->now) give_back(v, v->now, 1);
        v->now = v->next[k].img;
        v->now_seek = v->seek;
        v->nnext -= k + 1;
        memmove(v->next, v->next + k + 1, (size_t)v->nnext * sizeof *v->next);
    }
    glActiveTexture(GL_TEXTURE0);
    if (!v->now || bind(v->now)) return 0;
    rate(v->app, v->info.fps);
    static const float turns[4][4] = { { 1, 0, 0, 1 }, { 0, 1, -1, 0 }, { -1, 0, 0, -1 }, { 0, -1, 1, 0 } };
    float w = (float)v->app->width, h = (float)v->app->height;
    AImageCropRect c = { 0, 0, 0, 0 };
    AImage_getCropRect(v->now, &c);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glBindSampler(0, 0);
    glUseProgram(prog);
    glUniform4f(u_box, 2 * (float)b.x / w - 1, 1 - 2 * (float)b.y / h, 2 * (float)(b.x + b.w) / w - 1, 1 - 2 * (float)(b.y + b.h) / h);
    glUniform4fv(u_turn, 1, turns[v->info.turn / 90]);
    glUniform4f(u_crop, (float)c.left, (float)c.top, (float)c.right, (float)c.bottom);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    return 1;
}

int capk_video_ended(const capk_video *v)
{
    return v->now_seek == v->seek && !v->nnext && GET(&v->ended) == v->seek && GET(&v->out) <= 1;
}

const capk_video_info *capk_video_about(const capk_video *v) { return &v->info; }

void capk_video_seek(capk_video *v, int64_t ms, int exact)
{
    for (int i = 0; i < v->nnext; i++) give_back(v, v->next[i].img, 0);
    v->nnext = 0;
    v->seek++;
    ask(v, (request){ v->seek, exact, ms > 0 ? ms * 1000 : 0 });
}

static void on_end(void *data)                  /* the thread is over, and its codec gone */
{
    capk_video *v = data;
    if (v->reader) {
        AImageReader_setImageListener(v->reader, NULL);
        AImageReader_delete(v->reader);
    }
    close(v->pipe[0]);
    if (capk_post(free, v)) LOGE("video: not freed");           /* after an on_image that is on its way */
}

void capk_video_close(capk_video *v)
{
    if (!v) return;
    v->closed = 1;
    LOGI("video: %d pictures drawn, %d skipped", v->drawn, v->skipped);
    for (int i = 0; i < v->nnext; i++) give_back(v, v->next[i].img, 0);
    if (v->now) give_back(v, v->now, 1);
    v->nnext = 0;
    v->now = NULL;
    rate(v->app, 0);
    close(v->pipe[1]);
}

capk_video *capk_video_open(capk_app *a, int fd, int64_t ms, capk_video_fn *fn, void *user)
{
    capk_video *v = calloc(1, sizeof *v);
    if (v) {
        v->app = a;
        v->fn = fn;
        v->user = user;
        v->fd = fd;
        v->held = v->until = -1;
        v->now_seek = -1;
        if (!pipe2(v->pipe, O_CLOEXEC | O_NONBLOCK)) {
            capk_video_seek(v, ms, 1);
            if (!capk_thread(work, on_end, v)) return v;
            close(v->pipe[0]);
            close(v->pipe[1]);
        }
        free(v);
    }
    if (fd >= 0) close(fd);
    return NULL;
}

/* ------------------------------------------------------------------ a still */

typedef struct { const uint8_t *p[3]; int len[3], row[3], step[3]; } planes;

static int plane_at(const planes *f, int k, int x, int y)
{
    int i = y * f->row[k] + x * f->step[k];
    return i < f->len[k] ? f->p[k][i] : k ? 128 : 16;
}

/* img, made smaller to fit in max and turned upright, as RGB */
static int shrink(const AImage *img, const capk_video_info *info, AMediaFormat *format, int max, capk_canvas *to)
{
    planes f;
    AImageCropRect c = { 0, 0, 0, 0 };
    int w = info->w, h = info->h, big = w > h ? w : h;
    for (int k = 0; k < 3; k++) {
        uint8_t *p;
        int32_t row, step;
        if (AImage_getPlaneData(img, k, &p, &f.len[k]) != AMEDIA_OK || AImage_getPlaneRowStride(img, k, &row) != AMEDIA_OK ||
            AImage_getPlanePixelStride(img, k, &step) != AMEDIA_OK) return -1;
        f.p[k] = p; f.row[k] = row; f.step[k] = step;
    }
    AImage_getCropRect(img, &c);
    int cw = c.right - c.left, ch = c.bottom - c.top;
    if (cw <= 0 || ch <= 0) return -1;
    if (big > max) { w = (int)((int64_t)w * max / big); h = (int)((int64_t)h * max / big); }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *to = (capk_canvas){ calloc((size_t)w * (size_t)h, 4), w, h, w };
    if (!to->px) return -1;
    /* Y is 16..235 unless the file says it is full; its color is BT.601 in small videos and BT.709 in
       big ones, unless it says */
    int standard = get(format, AMEDIAFORMAT_KEY_COLOR_STANDARD), full = get(format, AMEDIAFORMAT_KEY_COLOR_RANGE) == 1;
    int hd = standard ? standard == 1 : info->w * info->h >= 1280 * 720;
    float ys = full ? 1 : 255 / 219.0f, cs = full ? 1 : 255 / 224.0f;
    float rv = (hd ? 1.5748f : 1.402f) * cs, gu = (hd ? -0.1873f : -0.3441f) * cs, gv = (hd ? -0.4681f : -0.7141f) * cs,
          bu = (hd ? 1.8556f : 1.772f) * cs;
    enum { N = 4 };                             /* samples of a pixel, across and down */
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int sum[3] = { 0, 0, 0 };
        for (int i = 0; i < N * N; i++) {
            float px = ((float)x + ((float)(i % N) + 0.5f) / N) / (float)w, py = ((float)y + ((float)(i / N) + 0.5f) / N) / (float)h;
            float u = info->turn == 90 ? py : info->turn == 180 ? 1 - px : info->turn == 270 ? 1 - py : px;
            float v = info->turn == 90 ? 1 - px : info->turn == 180 ? 1 - py : info->turn == 270 ? px : py;
            int sx = c.left + (int)(u * (float)cw), sy = c.top + (int)(v * (float)ch);
            sum[0] += plane_at(&f, 0, sx, sy);
            for (int k = 1; k < 3; k++) sum[k] += plane_at(&f, k, sx / 2, sy / 2);
        }
        float Y = ((float)sum[0] / (N * N) - (full ? 0 : 16)) * ys, U = (float)sum[1] / (N * N) - 128, V = (float)sum[2] / (N * N) - 128;
        float rgb[3] = { Y + rv * V, Y + gu * U + gv * V, Y + bu * U };
        int q[3];
        for (int k = 0; k < 3; k++) q[k] = rgb[k] < 0 ? 0 : rgb[k] > 255 ? 255 : (int)(rgb[k] + 0.5f);
        to->px[y * w + x] = RGB(q[0], q[1], q[2]);
    }
    return 0;
}

int capk_video_still(int fd, int64_t ms, int max, capk_canvas *img, capk_video_info *about)
{
    source s;
    capk_video_info info;
    AImageReader *reader = NULL;
    ANativeWindow *window;
    AImage *got = NULL;
    int64_t us, give_up = capk_now_ns() + GIVE_UP;
    memset(img, 0, sizeof *img);
    int bad = source_open(&s, fd, &info);
    if (about) *about = info;
    if (!bad) bad = AImageReader_new(get(s.format, AMEDIAFORMAT_KEY_WIDTH), get(s.format, AMEDIAFORMAT_KEY_HEIGHT), AIMAGE_FORMAT_YUV_420_888,
                                     2, &reader) != AMEDIA_OK || AImageReader_getWindow(reader, &window) != AMEDIA_OK;
    if (!bad) bad = source_start(&s, window) || (ms > 0 && source_seek(&s, ms * 1000));
    ssize_t i = -1;
    while (!bad && i < 0) {
        i = source_next(&s, &us);
        bad = i == -2 || (i < 0 && s.ended);
    }
    if (!bad) {
        AMediaCodec_releaseOutputBuffer(s.codec, (size_t)i, true);
        while (AImageReader_acquireNextImage(reader, &got) != AMEDIA_OK && capk_now_ns() < give_up)
            nanosleep(&(struct timespec){ 0, 2000000 }, NULL);
        bad = !got || shrink(got, &info, s.format, max, img);
    }
    if (got) AImage_delete(got);
    source_close(&s);
    if (reader) AImageReader_delete(reader);
    return bad ? -1 : 0;
}
