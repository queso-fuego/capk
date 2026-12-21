/* Images: encoded bytes into a canvas with AImageDecoder (libjnigraphics), which decodes
   whatever formats the device does, and animated GIF and WebP frame by frame. An app that
   never decodes does not link libjnigraphics. And a canvas into the bytes of a PNG file. */
#include "capk.h"
#include <android/imagedecoder.h>
#include <stdlib.h>
#include <string.h>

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

/* ------------------------------------------------------------------ saving */

typedef struct { char *data; size_t size, room; } bytes;

static bool add_bytes(void *user, const void *data, size_t size)
{
    bytes *b = user;
    if (b->room - b->size < size) {
        size_t room = 2 * b->room + size + 4096;
        char *more = realloc(b->data, room);
        if (!more) return false;
        b->data = more;
        b->room = room;
    }
    memcpy(b->data + b->size, data, size);
    b->size += size;
    return true;
}

int capk_image_save(capk_app *a, const char *name, const capk_canvas *c)
{
    AndroidBitmapInfo info = { (uint32_t)c->w, (uint32_t)c->h, (uint32_t)c->stride * 4,
                               ANDROID_BITMAP_FORMAT_RGBA_8888, ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE };
    bytes b = { NULL, 0, 0 };
    int r = AndroidBitmap_compress(&info, ADATASPACE_SRGB, c->px, ANDROID_BITMAP_COMPRESS_FORMAT_PNG, 100, &b, add_bytes);
    if (r) LOGE("image: making %s failed (%d)", name, r);
    else r = capk_save(a, name, b.data, b.size);
    free(b.data);
    return r ? -1 : 0;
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
    capk_timer timer;               /* for due */
};

/* how long the current frame shows. As browsers do, a GIF's 0 or 10 ms means 100 ms. */
static int64_t duration(capk_anim *m)
{
    int64_t ns = AImageDecoder_getFrameInfo(m->d, m->info) == ANDROID_IMAGE_DECODER_SUCCESS
                 ? AImageDecoderFrameInfo_getDuration(m->info) : 0;
    return ns > 10000000 ? ns : 100000000;
}

static void on_timer(void *data) { capk_redraw(((capk_anim *)data)->a); }

static void arm(capk_anim *m)
{
    int64_t ns = m->due - capk_now_ns();
    capk_timer_start(&m->timer, ns > 0 ? (int)((ns + 999999) / 1000000) : 0, on_timer, m);
}

static void stop(capk_anim *m)                  /* the last frame stays */
{
    capk_timer_free(&m->timer);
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
    if (open_decoder(copy, size, max_w, max_h, &m->d, &m->img) || decode_frame(m->d, &m->img)) {
        capk_anim_close(m);
        return NULL;
    }
    if (!AImageDecoder_isAnimated(m->d)) { stop(m); return m; }
    m->repeat = AImageDecoder_getRepeatCount(m->d);
    m->info = AImageDecoderFrameInfo_create();
    if (!m->info) { LOGE("image: cannot animate"); stop(m); return m; }
    m->due = capk_now_ns() + duration(m);
    arm(m);
    return m;
}

int capk_anim_animated(const capk_anim *m) { return m->d != NULL || m->plays > 0; }

const capk_canvas *capk_anim_frame(capk_anim *m)
{
    int64_t now = capk_now_ns();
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
