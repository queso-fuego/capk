/* runtime/video.c on the host, with Android's extractor, codec, image reader and EGL faked. The
 * "file" is pictures that are only their times; the test sees which ones the GPU is given, whether
 * each goes back once, and when the codec is asked for more. Run under ASan + UBSan, then TSan. */
#define TEST "video"
#include "check.h"
#include "capk.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <errno.h>
#include <fcntl.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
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
static void ms_sleep(int ms) { nanosleep(&(struct timespec){ ms / 1000, ms % 1000 * 1000000L }, NULL); }

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;        /* over all that is faked */
static int live;                        /* objects not deleted */
static void count(int by) { pthread_mutex_lock(&lock); live += by; pthread_mutex_unlock(&lock); }

/* as CHECK, on the codec's thread: what was wrong first is said at the end */
static const char *wrong;
#define CHECK_THERE(cond, what) do { if (!(cond)) __atomic_store_n(&wrong, what, __ATOMIC_RELAXED); } while (0)

/* ------------------------------------------------------------------ capk's loop */

static struct { capk_call *fn; void *data; } posts[4096];
static unsigned nposts, done;

int capk_post(capk_call *fn, void *data)
{
    pthread_mutex_lock(&lock);
    posts[nposts % 4096].fn = fn;
    posts[nposts++ % 4096].data = data;
    pthread_mutex_unlock(&lock);
    return 0;
}

static int turn_loop(void)              /* what was posted; how many */
{
    int n = 0;
    for (;; n++) {
        pthread_mutex_lock(&lock);
        capk_call *fn = done < nposts ? posts[done % 4096].fn : NULL;
        void *data = fn ? posts[done++ % 4096].data : NULL;
        pthread_mutex_unlock(&lock);
        if (!fn) return n;
        fn(data);
    }
}

typedef struct { capk_call *work, *end; void *data; } job;
static void *run(void *p)
{
    job j = *(job *)p;
    free(p);
    j.work(j.data);
    capk_post(j.end, j.data);
    return NULL;
}
int capk_thread(capk_call *work, capk_call *end, void *data)
{
    pthread_t t;
    job *j = malloc(sizeof *j);
    *j = (job){ work, end, data };
    if (pthread_create(&t, NULL, run, j)) return -1;
    pthread_detach(t);
    return 0;
}

/* ------------------------------------------------------------------ the phone */

#define STEP 40000                      /* us from one picture to the next */
static struct {
    int frames, whole;                  /* pictures; every whole-th can be decoded by itself */
    int turn, w, h;
    int breaks_at;                      /* the codec fails at this one; 0: never */
    int no_video, no_codec;
} file;

struct AMediaFormat { int video, requested; };
struct AMediaExtractor { int at; };
struct AMediaCodec { int q[4], nq, end, out, ended, told, started, fresh; ANativeWindow *window; uint8_t input[16]; };
struct AImage { int64_t t; AImageReader *of; int gpu; };
struct AImageReader { AImage *q[16]; int n, max, taken, most; AImageReader_ImageListener on; };

AMediaFormat *AMediaExtractor_getTrackFormat(AMediaExtractor *e, size_t i) { (void)e; AMediaFormat *f = calloc(1, sizeof *f); f->video = i == 1; count(1); return f; }
AMediaFormat *AMediaCodec_getOutputFormat(AMediaCodec *c) { (void)c; count(1); return calloc(1, sizeof(AMediaFormat)); }
media_status_t AMediaFormat_delete(AMediaFormat *f) { count(-1); free(f); return AMEDIA_OK; }
bool AMediaFormat_getString(AMediaFormat *f, const char *k, const char **s) { *s = f->video && !file.no_video ? "video/fake" : "audio/fake"; return !strcmp(k, "mime"); }
void AMediaFormat_setString(AMediaFormat *f, const char *k, const char *s) { (void)f; (void)k; (void)s; }
bool AMediaFormat_getInt64(AMediaFormat *f, const char *k, int64_t *v) { (void)f; *v = (int64_t)file.frames * STEP; return !strcmp(k, "durationUs"); }
bool AMediaFormat_getInt32(AMediaFormat *f, const char *k, int32_t *v)
{
    (void)f;
    *v = !strcmp(k, "width") ? file.w : !strcmp(k, "height") ? file.h : !strcmp(k, "rotation-degrees") ? file.turn : !strcmp(k, "frame-rate") ? 25 : 0;
    return *v != 0;
}
void AMediaFormat_setInt32(AMediaFormat *f, const char *k, int32_t v) { (void)f; (void)k; (void)v; }

AMediaExtractor *AMediaExtractor_new(void) { count(1); return calloc(1, sizeof(AMediaExtractor)); }
media_status_t AMediaExtractor_delete(AMediaExtractor *e) { count(-1); free(e); return AMEDIA_OK; }
media_status_t AMediaExtractor_setDataSourceFd(AMediaExtractor *e, int fd, off64_t at, off64_t n) { (void)e; (void)fd; (void)at; (void)n; return file.frames ? AMEDIA_OK : AMEDIA_ERROR_UNSUPPORTED; }
size_t AMediaExtractor_getTrackCount(AMediaExtractor *e) { (void)e; return 2; }
media_status_t AMediaExtractor_selectTrack(AMediaExtractor *e, size_t i) { (void)e; (void)i; return AMEDIA_OK; }
ssize_t AMediaExtractor_readSampleData(AMediaExtractor *e, uint8_t *b, size_t n)
{
    if (e->at >= file.frames || n < sizeof e->at) return -1;
    memcpy(b, &e->at, sizeof e->at);
    return sizeof e->at;
}
int64_t AMediaExtractor_getSampleTime(AMediaExtractor *e) { return (int64_t)e->at * STEP; }
bool AMediaExtractor_advance(AMediaExtractor *e) { return ++e->at < file.frames; }
media_status_t AMediaExtractor_seekTo(AMediaExtractor *e, int64_t us, SeekMode mode)
{
    int i = (int)(us / STEP);
    if (i >= file.frames) i = file.frames - 1;
    e->at = i / file.whole * file.whole;
    return mode == AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC ? AMEDIA_OK : AMEDIA_ERROR_UNSUPPORTED;
}

AMediaCodec *AMediaCodec_createDecoderByType(const char *m) { (void)m; if (file.no_codec) return NULL; count(1); return calloc(1, sizeof(AMediaCodec)); }
media_status_t AMediaCodec_delete(AMediaCodec *c) { count(-1); free(c); return AMEDIA_OK; }
media_status_t AMediaCodec_configure(AMediaCodec *c, const AMediaFormat *f, ANativeWindow *w, AMediaCrypto *x, uint32_t y) { (void)f; (void)x; (void)y; c->window = w; return AMEDIA_OK; }
media_status_t AMediaCodec_start(AMediaCodec *c) { c->started = c->fresh = 1; return AMEDIA_OK; }
media_status_t AMediaCodec_stop(AMediaCodec *c) { c->started = 0; return AMEDIA_OK; }
static int lost_setup;                  /* a codec was flushed before it gave anything back */
static int held_back;                   /* it may say "later" this many times before it gives */
media_status_t AMediaCodec_flush(AMediaCodec *c)
{
    if (c->fresh) lost_setup++;
    c->nq = c->end = c->ended = 0;
    c->out = 0;
    return AMEDIA_OK;
}
uint8_t *AMediaCodec_getInputBuffer(AMediaCodec *c, size_t i, size_t *n) { (void)i; *n = sizeof c->input; return c->input; }
ssize_t AMediaCodec_dequeueInputBuffer(AMediaCodec *c, int64_t us) { (void)us; return c->nq < 4 ? c->nq : -1; }
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *c, size_t i, off_t at, size_t n, uint64_t t, uint32_t flags)
{
    (void)at;
    int frame;
    memcpy(&frame, c->input, sizeof frame);
    if (flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) frame = -1;
    else CHECK_THERE(n == sizeof frame && t == (uint64_t)frame * STEP, "input at the wrong time");
    CHECK_THERE((int)i == c->nq, "input buffers out of order");
    c->q[c->nq++] = frame;
    return AMEDIA_OK;
}
ssize_t AMediaCodec_dequeueOutputBuffer(AMediaCodec *c, AMediaCodecBufferInfo *b, int64_t us)
{
    (void)us;
    if (c->fresh && held_back && c->told++ < held_back) { ms_sleep(1); return AMEDIACODEC_INFO_TRY_AGAIN_LATER; }
    if (c->fresh) { c->fresh = 0; return AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED; }
    if (!c->nq || c->ended || c->out >= 3) { ms_sleep(1); return AMEDIACODEC_INFO_TRY_AGAIN_LATER; }
    int frame = c->q[0];
    memmove(c->q, c->q + 1, (size_t)--c->nq * sizeof *c->q);
    if (file.breaks_at && frame >= file.breaks_at) return -1000;
    c->out++;
    c->ended = frame < 0;
    *b = (AMediaCodecBufferInfo){ 0, frame < 0 ? 0 : 1, frame < 0 ? 0 : (int64_t)frame * STEP, frame < 0 ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0 };
    return frame < 0 ? 100000 : frame;
}
static void into_reader(AImageReader *r, int64_t t)
{
    AImage *img = calloc(1, sizeof *img);
    *img = (AImage){ t, r, 0 };
    pthread_mutex_lock(&lock);
    live++;
    CHECK_THERE(r->n < 16, "the reader is full");
    r->q[r->n++] = img;
    if (r->n + r->taken > r->most) r->most = r->n + r->taken;
    AImageReader_ImageListener on = r->on;
    pthread_mutex_unlock(&lock);
    if (on.onImageAvailable) on.onImageAvailable(on.context, r);
}
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *c, size_t i, bool show)
{
    c->out--;
    if (show) into_reader((AImageReader *)c->window, (int64_t)i * STEP * 1000);
    return AMEDIA_OK;
}
media_status_t AMediaCodec_releaseOutputBufferAtTime(AMediaCodec *c, size_t i, int64_t t)
{
    CHECK_THERE(t / 1000 == (int64_t)i * STEP, "a picture is shown at another's time");
    c->out--;
    into_reader((AImageReader *)c->window, t);
    return AMEDIA_OK;
}

/* ------------------------------------------------------------------ its image reader and GPU */

static int most_out;                    /* pictures that were out at once, in any reader */
media_status_t AImageReader_newWithUsage(int32_t w, int32_t h, int32_t f, uint64_t u, int32_t max, AImageReader **r)
{
    CHECK_THERE(w == file.w && h == file.h && (f == AIMAGE_FORMAT_YUV_420_888 || (f == AIMAGE_FORMAT_PRIVATE && u == AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE)), "a reader of the wrong kind");
    *r = calloc(1, sizeof **r);
    (*r)->max = max;
    count(1);
    return AMEDIA_OK;
}
media_status_t AImageReader_new(int32_t w, int32_t h, int32_t f, int32_t max, AImageReader **r) { return AImageReader_newWithUsage(w, h, f, 0, max, r); }
void AImageReader_delete(AImageReader *r)
{
    pthread_mutex_lock(&lock);
    CHECK(!r->taken, "%d pictures were not given back", r->taken);
    CHECK(r->most <= r->max, "%d pictures out at once, of %d", r->most, r->max);
    if (r->most > most_out) most_out = r->most;
    for (int i = 0; i < r->n; i++) { free(r->q[i]); live--; }
    live--;
    pthread_mutex_unlock(&lock);
    free(r);
}
media_status_t AImageReader_getWindow(AImageReader *r, ANativeWindow **w) { *w = (ANativeWindow *)r; return AMEDIA_OK; }
media_status_t AImageReader_setImageListener(AImageReader *r, AImageReader_ImageListener *l)
{
    pthread_mutex_lock(&lock);
    r->on = l ? *l : (AImageReader_ImageListener){ 0 };
    pthread_mutex_unlock(&lock);
    return AMEDIA_OK;
}
media_status_t AImageReader_acquireNextImage(AImageReader *r, AImage **img)
{
    pthread_mutex_lock(&lock);
    *img = r->n ? r->q[0] : NULL;
    if (r->n) { memmove(r->q, r->q + 1, (size_t)--r->n * sizeof *r->q); r->taken++; }
    pthread_mutex_unlock(&lock);
    return *img ? AMEDIA_OK : AMEDIA_ERROR_UNKNOWN;
}
static const AImage *sampled;           /* what the GPU's texture shows */
static int fences;
static void end_image(AImage *img)
{
    pthread_mutex_lock(&lock);
    img->of->taken--;
    live--;
    pthread_mutex_unlock(&lock);
    free(img);
}
void AImage_delete(AImage *img) { CHECK(!img->gpu, "a picture that was drawn goes back without a fence"); end_image(img); }
void AImage_deleteAsync(AImage *img, int fence)
{
    if (fence >= 0) { fences--; close(fence); }
    end_image(img);
}
media_status_t AImage_getTimestamp(const AImage *img, int64_t *t) { *t = img->t; return AMEDIA_OK; }
media_status_t AImage_getHardwareBuffer(const AImage *img, AHardwareBuffer **b) { *b = (AHardwareBuffer *)(uintptr_t)img; return AMEDIA_OK; }
media_status_t AImage_getCropRect(const AImage *img, AImageCropRect *c) { (void)img; *c = (AImageCropRect){ 0, 0, file.w, file.h }; return AMEDIA_OK; }
static uint8_t luma[64 * 64], chroma[64 * 64];  /* a still: rows of 64, the chroma's pixels two bytes apart */
media_status_t AImage_getPlaneData(const AImage *img, int k, uint8_t **d, int *n) { (void)img; *d = k ? chroma + k - 1 : luma; *n = k ? 64 * 32 - k + 1 : 64 * 64; return AMEDIA_OK; }
media_status_t AImage_getPlaneRowStride(const AImage *img, int k, int32_t *v) { (void)img; (void)k; *v = 64; return AMEDIA_OK; }
media_status_t AImage_getPlanePixelStride(const AImage *img, int k, int32_t *v) { (void)img; *v = k ? 2 : 1; return AMEDIA_OK; }

int capk__gl_context = 1;
static int images;                      /* EGLImages not destroyed */
static void *f_client(const AHardwareBuffer *b) { return (void *)(uintptr_t)b; }
static void *f_create(EGLDisplay d, EGLContext c, EGLenum t, EGLClientBuffer b, const EGLint *a) { (void)d; (void)c; (void)t; (void)a; images++; return b; }
static EGLBoolean f_destroy(EGLDisplay d, void *e) { (void)d; (void)e; images--; return EGL_TRUE; }
static void f_texture(GLenum t, void *e) { (void)t; ((AImage *)e)->gpu = 1; sampled = e; }
static EGLSync f_sync(EGLDisplay d, EGLenum t, const EGLint *a) { (void)d; (void)t; (void)a; return &images; }
static EGLBoolean f_unsync(EGLDisplay d, EGLSync s) { (void)d; (void)s; return EGL_TRUE; }
static EGLint f_fence(EGLDisplay d, EGLSync s) { (void)d; (void)s; fences++; return open("/dev/null", O_RDONLY); }
__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *s)
{
    typedef __eglMustCastToProperFunctionPointerType fn;
    return !strcmp(s, "eglGetNativeClientBufferANDROID") ? (fn)f_client : !strcmp(s, "eglCreateImageKHR") ? (fn)f_create :
           !strcmp(s, "eglDestroyImageKHR") ? (fn)f_destroy : !strcmp(s, "glEGLImageTargetTexture2DOES") ? (fn)f_texture :
           !strcmp(s, "eglCreateSyncKHR") ? (fn)f_sync : !strcmp(s, "eglDestroySyncKHR") ? (fn)f_unsync : !strcmp(s, "eglDupNativeFenceFDANDROID") ? (fn)f_fence : NULL;
}
EGLDisplay eglGetCurrentDisplay(void) { return &images; }
EGLContext eglGetCurrentContext(void) { return &images; }
EGLint eglGetError(void) { return 0; }
unsigned capk_gl_program(const char *v, const char *f) { (void)v; (void)f; return 1; }
static int draws;
static float box[4], turn[4];
GLint glGetUniformLocation(GLuint p, const GLchar *n) { (void)p; return !strcmp(n, "box") ? 1 : !strcmp(n, "turn") ? 2 : 3; }
void glUniform4f(GLint l, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { if (l == 1) { box[0] = a; box[1] = b; box[2] = c; box[3] = d; } }
void glUniform4fv(GLint l, GLsizei n, const GLfloat *v) { (void)l; (void)n; memcpy(turn, v, sizeof turn); }
void glDrawArrays(GLenum m, GLint f, GLsizei n) { (void)m; (void)f; (void)n; draws++; }
void glUseProgram(GLuint p) { (void)p; }
void glUniform1i(GLint l, GLint v) { (void)l; (void)v; }
void glGenVertexArrays(GLsizei n, GLuint *v) { (void)n; *v = 1; }
void glGenTextures(GLsizei n, GLuint *v) { (void)n; *v = 1; }
void glBindTexture(GLenum t, GLuint x) { (void)t; (void)x; }
void glTexParameteri(GLenum t, GLenum k, GLint v) { (void)t; (void)k; (void)v; }
void glActiveTexture(GLenum t) { (void)t; }
void glDisable(GLenum c) { (void)c; }
void glBindSampler(GLuint u, GLuint s) { (void)u; (void)s; }
void glBindVertexArray(GLuint v) { (void)v; }
void glFlush(void) { }
void glFinish(void) { }
static float window_rate = -1;
int32_t ANativeWindow_setFrameRate(ANativeWindow *w, float r, int8_t c) { (void)w; (void)c; window_rate = r; return 0; }

/* ------------------------------------------------------------------ the tests */

static capk_app app = { .width = 100, .height = 200, .window = (ANativeWindow *)&app };
static int said[3];                     /* how often on_video heard each */
static int user;

static void on_video(capk_app *a, void *u, int what) { CHECK(a == &app && u == &user, "fn gets something else"); said[what]++; }

static int wait_for(int what, int times)        /* 1: it was said that often */
{
    for (int i = 0; i < 5000; i++) {
        turn_loop();
        if (said[what] >= times) return 1;
        ms_sleep(1);
    }
    return 0;
}

static capk_video *open_at(int64_t ms)
{
    memset(said, 0, sizeof said);
    return capk_video_open(&app, open("/proc/self/exe", O_RDONLY), ms, on_video, &user);
}

static void close_all(capk_video *v)
{
    capk_video_close(v);
    for (int i = 0; i < 5000; i++) {
        turn_loop();
        pthread_mutex_lock(&lock);
        int left = live;
        pthread_mutex_unlock(&lock);
        if (!left) break;
        ms_sleep(1);
    }
    turn_loop();
    ms_sleep(2);
    turn_loop();
    CHECK(!live && !images && !fences, "%d objects, %d EGLImages and %d fences are left", live, images, fences);
}

/* the picture drawn at us, by its number; -1: none */
static int draw(capk_video *v, int64_t us)
{
    turn_loop();
    return capk_video_draw(v, (capk_box){ 10, 50, 80, 45 }, us) ? (int)(sampled->t / 1000 / STEP) : -1;
}

/* drawn at us, after a while for it to be decoded */
static int draw_soon(capk_video *v, int64_t us, int want)
{
    int got = -1;
    for (int i = 0; i < 3000 && (got = draw(v, us)) != want; i++) ms_sleep(1);
    return got;
}

static void test_plays(void)
{
    file.frames = 60;
    capk_video *v = open_at(0);
    CHECK(wait_for(CAPK_VIDEO_READY, 1) && wait_for(CAPK_VIDEO_FRAME, 1), "nothing comes");
    const capk_video_info *f = capk_video_about(v);
    CHECK(!strcmp(f->codec, "fake") && f->w == 64 && f->h == 36 && !f->turn && f->fps == 25 && f->sound && f->ms == 2400, "it is something else");
    for (int i = 0; i < 60; i++) {
        int got = draw_soon(v, i * STEP + 10, i);
        CHECK(got == i, "picture %d at the time of %d", got, i);
        CHECK(draw(v, i * STEP + STEP - 1) == i, "picture %d does not stay", i);
        CHECK(capk_video_ended(v) == (i == 59) || i >= 59, "it ends at picture %d", i);
    }
    for (int i = 0; i < 1000 && !capk_video_ended(v); i++) { draw(v, 60 * STEP); ms_sleep(1); }
    CHECK(capk_video_ended(v), "it does not end");
    CHECK(window_rate == 25, "the display is not told of 25 pictures a second");
    CHECK(said[CAPK_VIDEO_FRAME] == 1, "the first picture came %d times", said[CAPK_VIDEO_FRAME]);
    CHECK(box[0] > -0.81f && box[0] < -0.79f && box[1] > 0.49f && box[1] < 0.51f && box[2] > 0.79f && box[2] < 0.81f && box[3] > 0.04f && box[3] < 0.06f, "drawn elsewhere");
    /* back, after the end */
    capk_video_seek(v, 400, 1);
    CHECK(!capk_video_ended(v), "it is at its end after a seek");
    CHECK(wait_for(CAPK_VIDEO_FRAME, 2) && draw(v, 400000) == 10, "no way back from the end");
    /* the context is lost: the same picture is there in the next */
    capk__gl_context++;
    sampled = NULL;
    CHECK(draw(v, 400000) == 10, "it is lost with the context");
    /* late: it goes to where it should be */
    CHECK(draw_soon(v, 40 * STEP, 40) == 40, "it does not catch up");
    close_all(v);
    CHECK(window_rate == 0, "the display still keeps to the video");
}

static void test_seeks(void)
{
    file.frames = 100;
    file.whole = 30;
    static const int to[] = { 0, 1, 29, 30, 31, 59, 99, 45, 12, 98 };
    for (int begin = 0; begin < 100; begin += 33) {
        capk_video *v = open_at(begin * STEP / 1000);
        CHECK(wait_for(CAPK_VIDEO_FRAME, 1), "nothing comes");
        int got = draw(v, begin * STEP);
        CHECK(got == begin, "opened at %d, it is at %d", begin, got);
        for (size_t i = 0; i < sizeof to / sizeof *to; i++) {
            /* between two pictures it is the one before that is seen */
            capk_video_seek(v, to[i] * STEP / 1000 + 20, 1);
            CHECK(draw(v, to[i] * STEP + 20000) >= 0, "nothing is drawn while it seeks");
            CHECK(wait_for(CAPK_VIDEO_FRAME, (int)i * 2 + 2), "no picture at %d", to[i]);
            got = draw(v, to[i] * STEP + 20000);
            CHECK(got == to[i], "picture %d, not %d, after a seek", got, to[i]);
            /* not exact: first the whole one before it, then up to it */
            capk_video_seek(v, to[i] * STEP / 1000, 0);
            CHECK(wait_for(CAPK_VIDEO_FRAME, (int)i * 2 + 3), "no picture near %d", to[i]);
            got = draw(v, 0);
            CHECK(got == to[i] / 30 * 30, "picture %d first, near %d", got, to[i]);
            CHECK(draw_soon(v, to[i] * STEP, to[i]) == to[i], "it does not come to %d", to[i]);
        }
        close_all(v);
    }
    /* many at once: the last one counts */
    capk_video *v = open_at(0);
    for (int k = 0; k < 40; k++) {
        int last = 0;
        for (int i = 0; i <= rand() % 5; i++) capk_video_seek(v, (last = rand() % 100) * STEP / 1000, 1);
        if (k % 3 == 0) { draw(v, rand() % 100 * STEP); continue; }
        CHECK(draw_soon(v, last * STEP, last) == last, "after some seeks it is not at the last");
    }
    close_all(v);
    /* a codec that was given its first input and seeks before it gave anything */
    held_back = 20;
    v = open_at(0);
    CHECK(wait_for(CAPK_VIDEO_READY, 1), "it does not open");
    ms_sleep(5);
    capk_video_seek(v, 45 * STEP / 1000, 1);
    CHECK(draw_soon(v, 45 * STEP, 45) == 45, "an early seek does not arrive");
    CHECK(!lost_setup, "the codec was flushed before it had begun");
    close_all(v);
    held_back = 0;
}

static void test_bad(void)
{
    file.frames = 100;
    file.breaks_at = 50;
    capk_video *v = open_at(0);
    for (int i = 0; i < 2000 && !said[CAPK_VIDEO_FAILED]; i++) { draw(v, 100 * STEP); ms_sleep(1); }
    CHECK(said[CAPK_VIDEO_FAILED] == 1 && draw(v, 100 * STEP) == 49, "a codec that stops is not told of, or the last picture is gone");
    capk_video_seek(v, 0, 1);
    ms_sleep(20);
    CHECK(draw(v, 0) == 49 && said[CAPK_VIDEO_FAILED] == 1, "it goes on after it failed");
    close_all(v);
    file.breaks_at = 0;
    for (int i = 0; i < 3; i++) {
        file.no_codec = i == 0;
        file.no_video = i == 1;
        v = i == 2 ? capk_video_open(&app, -1, 0, on_video, &user) : open_at(0);
        if (i == 2) memset(said, 0, sizeof said);
        CHECK(wait_for(CAPK_VIDEO_FAILED, 1) && !said[CAPK_VIDEO_READY + 1], "what does not open is not told of");
        CHECK(draw(v, 0) == -1, "something is drawn of nothing");
        close_all(v);
    }
    file.no_codec = file.no_video = 0;
    /* closed at any moment */
    for (int i = 0; i < 60; i++) {
        v = open_at(i % 3 * 1000);
        for (int k = 0; k < i % 7; k++) { draw(v, k * STEP); if (k % 2) ms_sleep(1); if (k == 3) capk_video_seek(v, 2000, i & 1); }
        memset(said, 0, sizeof said);
        capk_video_close(v);
        turn_loop();
        CHECK(!said[0] && !said[1] && !said[2], "fn is called after the end");
        if (i % 5 == 0) close_all(NULL);
    }
    close_all(NULL);
    CHECK(most_out >= 4, "it does not decode ahead: %d", most_out);
}

static void test_still(void)
{
    /* white at the top left, red at the right, black below */
    for (int y = 0; y < 36; y++) for (int x = 0; x < 64; x++) {
        luma[y * 64 + x] = y >= 18 ? 16 : x < 32 ? 235 : 81;
        chroma[y / 2 * 64 + x / 2 * 2] = y >= 18 || x < 32 ? 128 : 90;
        chroma[y / 2 * 64 + x / 2 * 2 + 1] = y >= 18 || x < 32 ? 128 : 240;
    }
    static const int turns[] = { 0, 90, 180, 270 };
    for (int i = 0; i < 4; i++) {
        capk_canvas c;
        capk_video_info f;
        file.turn = turns[i];
        NEED(!capk_video_still(open("/proc/self/exe", O_RDONLY), 1000, 32, &c, &f), "no still");
        int side = i & 1;
        CHECK(f.turn == turns[i] && f.w == (side ? 36 : 64) && c.w == (side ? 18 : 32) && c.h == (side ? 32 : 18), "a still of %dx%d", c.w, c.h);
        /* the four corners, clockwise from the top left; turning it moves each on by one */
        uint32_t at[4] = { c.px[c.w + 1], c.px[c.w + c.w - 2], c.px[(c.h - 2) * c.w + c.w - 2], c.px[(c.h - 2) * c.w + 1] };
        uint32_t white = at[i], red = at[(1 + i) % 4], black = at[(2 + i) % 4];
        CHECK(white == RGB(255, 255, 255) && black == RGB(0, 0, 0), "turned %d: white is %08x, black %08x", turns[i], white, black);
        CHECK((red & 255) > 245 && (red >> 8 & 255) < 10 && (red >> 16 & 255) < 10, "turned %d: red is %08x", turns[i], red);
        free(c.px);
        CHECK(!live, "%d objects are left", live);
    }
    file.turn = 0;
    capk_canvas c;
    file.no_video = 1;
    CHECK(capk_video_still(open("/proc/self/exe", O_RDONLY), 0, 32, &c, NULL) == -1 && !c.px && !live, "a still of nothing");
    file.no_video = 0;
}

int main(void)
{
    file.w = 64; file.h = 36; file.whole = 1;
    srand(1);
    test_plays();
    test_seeks();
    test_bad();
    test_still();
    CHECK(!wrong, "%s", wrong);
    if (!fails) printf("ok   video: plays in order, catches up, seeks to the picture, gives every one back (%d checks)\n", checks);
    return fails != 0;
}
