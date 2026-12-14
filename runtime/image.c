/* Images: encoded bytes into a canvas with AImageDecoder (libjnigraphics), which decodes
   whatever formats the device does, and animated GIF and WebP frame by frame. An app that
   never decodes does not link libjnigraphics. */
#include "capk.h"
#include <android/imagedecoder.h>
#include <android/looper.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define MAX_SIDE 16384               /* larger sides are refused: 1 GiB of pixels at most */

/* A decoder for the bytes, set up for a canvas (RGBA 8888, sRGB) of at most max_w x max_h,
   and that canvas, cleared: 0, or -1 with nothing left to free. */
static int open_decoder(const void *data, size_t size, int max_w, int max_h, AImageDecoder **out,
                        capk_canvas *img)
{
    memset(img, 0, sizeof *img);
    AImageDecoder *d = NULL;
    int r = AImageDecoder_createFromBuffer(data, size, &d);
    if (r != ANDROID_IMAGE_DECODER_SUCCESS) {
        LOGI("image: not an image I can decode (%s)", AImageDecoder_resultToString(r));
        return -1;
    }
    const AImageDecoderHeaderInfo *info = AImageDecoder_getHeaderInfo(d);
    int w = AImageDecoderHeaderInfo_getWidth(info), h = AImageDecoderHeaderInfo_getHeight(info);
    /* Shrink to fit max_w x max_h, keeping the shape (setTargetSize does not) */
    double k = 1;
    if (max_w > 0 && w > max_w) k = (double)max_w / w;
    if (max_h > 0 && h * k > max_h) k = (double)max_h / h;
    int tw = (int)(w * k + 0.5), th = (int)(h * k + 0.5);
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;

    /* The default format and color space are whatever suits the image; a canvas needs RGBA
       8888 in sRGB. */
    if (w <= 0 || h <= 0 || tw > MAX_SIDE || th > MAX_SIDE) r = ANDROID_IMAGE_DECODER_BAD_PARAMETER;
    else r = AImageDecoder_setAndroidBitmapFormat(d, ANDROID_BITMAP_FORMAT_RGBA_8888);
    if (r == ANDROID_IMAGE_DECODER_SUCCESS && AImageDecoder_setDataSpace(d, ADATASPACE_SRGB))
        LOGI("image: no conversion to sRGB, colors as encoded");
    if (r == ANDROID_IMAGE_DECODER_SUCCESS && (tw != w || th != h))
        r = AImageDecoder_setTargetSize(d, tw, th);
    if (r == ANDROID_IMAGE_DECODER_SUCCESS && AImageDecoder_getMinimumStride(d) != (size_t)tw * 4)
        r = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;          /* RGBA 8888 rows are packed */
    uint32_t *px = r == ANDROID_IMAGE_DECODER_SUCCESS ? calloc((size_t)tw * th, 4) : NULL;
    if (!px) {
        if (r == ANDROID_IMAGE_DECODER_SUCCESS) r = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
        LOGE("image: %dx%d %s: %s", w, h, AImageDecoderHeaderInfo_getMimeType(info),
             AImageDecoder_resultToString(r));
        AImageDecoder_delete(d);
        return -1;
    }
    img->px = px;
    img->w = img->stride = tw;
    img->h = th;
    *out = d;
    return 0;
}

/* the decoder's current frame into img, over what is there: 0 or -1 */
static int decode_frame(AImageDecoder *d, capk_canvas *img)
{
    size_t stride = (size_t)img->stride * 4;
    int r = AImageDecoder_decodeImage(d, img->px, stride, stride * (size_t)img->h);
    if (r == ANDROID_IMAGE_DECODER_INCOMPLETE) {           /* cut short: the rest stays as it was */
        LOGI("image: incomplete, showing what there is");
        return 0;
    }
    if (r != ANDROID_IMAGE_DECODER_SUCCESS) LOGE("image: %s", AImageDecoder_resultToString(r));
    return r == ANDROID_IMAGE_DECODER_SUCCESS ? 0 : -1;
}

int capk_image_decode(const void *data, size_t size, int max_w, int max_h, capk_canvas *img)
{
    AImageDecoder *d;
    if (open_decoder(data, size, max_w, max_h, &d, img)) return -1;
    int r = decode_frame(d, img);
    AImageDecoder_delete(d);
    if (r) capk_image_free(img);
    return r;
}

void capk_image_free(capk_canvas *img)
{
    free(img->px);
    img->px = NULL;
    img->w = img->h = img->stride = 0;
}

/* ------------------------------------------------------------------ animations */

struct capk_anim {
    capk_app *a;
    capk_canvas img;                /* the frame shown: the next is decoded over it */
    AImageDecoder *d;               /* NULL for a still image, or once the animation is over */
    void *data;                     /* the bytes, which the decoder reads to the end */
    AImageDecoderFrameInfo *info;
    int32_t repeat, plays, frame;   /* plays: times through the last frame */
    int64_t due;                    /* CLOCK_MONOTONIC ns: when the next frame is */
    int timer;                      /* a timerfd for due, on the main looper; -1 */
};

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

/* how long the current frame shows. As browsers do, a GIF's 0 or 10 ms means 100 ms. */
static int64_t duration(capk_anim *m)
{
    int64_t ns = AImageDecoder_getFrameInfo(m->d, m->info) == ANDROID_IMAGE_DECODER_SUCCESS
                 ? AImageDecoderFrameInfo_getDuration(m->info) : 0;
    return ns > 10000000 ? ns : 100000000;
}

static int on_timer(int fd, int events, void *data)
{
    (void)events;
    capk_anim *m = data;
    uint64_t n;
    if (read(fd, &n, sizeof n) == (ssize_t)sizeof n) capk_redraw(m->a);
    return 1;
}

static void arm(capk_anim *m)
{
    struct itimerspec it = { { 0, 0 }, { (time_t)(m->due / 1000000000), (long)(m->due % 1000000000) } };
    if (m->timer >= 0 && timerfd_settime(m->timer, TFD_TIMER_ABSTIME, &it, NULL))
        LOGE("image: timerfd_settime failed");
}

static void stop(capk_anim *m)                  /* the last frame stays */
{
    if (m->timer >= 0) {
        ALooper_removeFd(ALooper_forThread(), m->timer);
        close(m->timer);
        m->timer = -1;
    }
    AImageDecoderFrameInfo_delete(m->info);
    m->info = NULL;
    AImageDecoder_delete(m->d);
    m->d = NULL;
    free(m->data);
    m->data = NULL;
}

capk_anim *capk_anim_open(capk_app *a, const void *data, size_t size, int max_w, int max_h)
{
    capk_anim *m = calloc(1, sizeof *m);
    void *copy = malloc(size ? size : 1);
    if (!m || !copy) { free(m); free(copy); return NULL; }
    memcpy(copy, data, size);
    m->a = a;
    m->data = copy;
    m->timer = -1;
    if (open_decoder(copy, size, max_w, max_h, &m->d, &m->img) || decode_frame(m->d, &m->img)) {
        capk_anim_close(m);
        return NULL;
    }
    if (!AImageDecoder_isAnimated(m->d)) { stop(m); return m; }
    m->repeat = AImageDecoder_getRepeatCount(m->d);
    m->info = AImageDecoderFrameInfo_create();
    m->timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (!m->info || m->timer < 0) { LOGE("image: cannot animate"); stop(m); return m; }
    ALooper_addFd(ALooper_forThread(), m->timer, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT,
                  on_timer, m);
    m->due = now_ns() + duration(m);
    arm(m);
    return m;
}

int capk_anim_animated(const capk_anim *m) { return m->d != NULL || m->plays > 0; }

const capk_canvas *capk_anim_frame(capk_anim *m)
{
    int64_t now = now_ns();
    if (!m->d || now < m->due) return &m->img;
    int r = AImageDecoder_advanceFrame(m->d);
    if (r == ANDROID_IMAGE_DECODER_FINISHED) {
        if (!m->plays++) LOGI("image: animation of %d frames", (int)m->frame + 1);
        if (m->repeat != ANDROID_IMAGE_DECODER_INFINITE && m->plays > m->repeat) {
            stop(m);
            return &m->img;
        }
        r = AImageDecoder_rewind(m->d);
        memset(m->img.px, 0, (size_t)m->img.stride * m->img.h * 4);   /* the first frame starts clear */
        m->frame = -1;
    }
    if (r != ANDROID_IMAGE_DECODER_SUCCESS || decode_frame(m->d, &m->img)) {
        if (r != ANDROID_IMAGE_DECODER_SUCCESS) LOGE("image: %s", AImageDecoder_resultToString(r));
        stop(m);
        return &m->img;
    }
    m->frame++;
    m->due += duration(m);
    if (m->due < now) m->due = now + duration(m);       /* late (nothing drew): no catching up */
    arm(m);
    return &m->img;
}

void capk_anim_close(capk_anim *m)
{
    if (!m) return;
    stop(m);
    capk_image_free(&m->img);
    free(m);
}
