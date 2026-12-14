/* Images: encoded bytes into a canvas with AImageDecoder (libjnigraphics, API 30), which
   decodes whatever formats the device does. An app that never calls capk_image_decode does
   not link libjnigraphics. */
#include "capk.h"
#include <android/imagedecoder.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIDE 16384               /* larger sides are refused: 1 GiB of pixels at most */

int capk_image_decode(const void *data, size_t size, int max_w, int max_h, capk_canvas *img)
{
    memset(img, 0, sizeof *img);
    AImageDecoder *d = NULL;
    int r = AImageDecoder_createFromBuffer(data, size, &d);
    if (r != ANDROID_IMAGE_DECODER_SUCCESS) { LOGI("image: not an image I can decode (%d)", r); return -1; }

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
    size_t stride = r == ANDROID_IMAGE_DECODER_SUCCESS ? AImageDecoder_getMinimumStride(d) : 0;
    if (r == ANDROID_IMAGE_DECODER_SUCCESS && stride != (size_t)tw * 4)
        r = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;          /* RGBA 8888 rows are packed */
    uint32_t *px = r == ANDROID_IMAGE_DECODER_SUCCESS ? calloc((size_t)tw * th, 4) : NULL;
    if (px) {
        r = AImageDecoder_decodeImage(d, px, stride, stride * (size_t)th);
        if (r == ANDROID_IMAGE_DECODER_INCOMPLETE) {       /* cut short: the rest stays clear */
            LOGI("image: incomplete, showing what there is");
            r = ANDROID_IMAGE_DECODER_SUCCESS;
        }
    } else if (r == ANDROID_IMAGE_DECODER_SUCCESS) {
        r = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
    }
    if (r != ANDROID_IMAGE_DECODER_SUCCESS) {
        LOGE("image: %dx%d %s: decoding failed (%d)", w, h, AImageDecoderHeaderInfo_getMimeType(info), r);
        free(px);
        AImageDecoder_delete(d);
        return -1;
    }
    AImageDecoder_delete(d);
    img->px = px;
    img->w = img->stride = tw;
    img->h = th;
    return 0;
}

void capk_image_free(capk_canvas *img)
{
    free(img->px);
    img->px = NULL;
    img->w = img->h = img->stride = 0;
}
