#ifndef _CAPK_ANDROID_IMAGEDECODER_H
#define _CAPK_ANDROID_IMAGEDECODER_H
/* AImageDecoder (libjnigraphics, API 30): PNG, JPEG, WebP, GIF, BMP, ICO, WBMP, HEIF and DNG
   into pixels. Only the API 30 functions: animation (advanceFrame) came in API 31, so an
   animated GIF or WebP decodes its first frame. */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <android/asset_manager.h>
#include <android/bitmap.h>
#include <android/data_space.h>
#include <android/rect.h>

enum {
    ANDROID_IMAGE_DECODER_SUCCESS = 0, ANDROID_IMAGE_DECODER_INCOMPLETE = -1,
    ANDROID_IMAGE_DECODER_ERROR = -2, ANDROID_IMAGE_DECODER_INVALID_CONVERSION = -3,
    ANDROID_IMAGE_DECODER_INVALID_SCALE = -4, ANDROID_IMAGE_DECODER_BAD_PARAMETER = -5,
    ANDROID_IMAGE_DECODER_INVALID_INPUT = -6, ANDROID_IMAGE_DECODER_SEEK_ERROR = -7,
    ANDROID_IMAGE_DECODER_INTERNAL_ERROR = -8, ANDROID_IMAGE_DECODER_UNSUPPORTED_FORMAT = -9,
    ANDROID_IMAGE_DECODER_FINISHED = -10, ANDROID_IMAGE_DECODER_INVALID_STATE = -11
};

typedef struct AImageDecoder AImageDecoder;
typedef struct AImageDecoderHeaderInfo AImageDecoderHeaderInfo;

int  AImageDecoder_createFromAAsset(AAsset *asset, AImageDecoder **out);
int  AImageDecoder_createFromFd(int fd, AImageDecoder **out);
int  AImageDecoder_createFromBuffer(const void *buffer, size_t length, AImageDecoder **out);
void AImageDecoder_delete(AImageDecoder *d);
int  AImageDecoder_setAndroidBitmapFormat(AImageDecoder *d, int32_t format);
int  AImageDecoder_setUnpremultipliedRequired(AImageDecoder *d, bool required);
int  AImageDecoder_setDataSpace(AImageDecoder *d, int32_t dataspace);
/* exactly width x height: the shape is not kept */
int  AImageDecoder_setTargetSize(AImageDecoder *d, int32_t width, int32_t height);
int  AImageDecoder_computeSampledSize(const AImageDecoder *d, int sample_size, int32_t *width,
                                      int32_t *height);
int  AImageDecoder_setCrop(AImageDecoder *d, ARect crop);
const AImageDecoderHeaderInfo *AImageDecoder_getHeaderInfo(const AImageDecoder *d);
size_t AImageDecoder_getMinimumStride(AImageDecoder *d);
/* size: at least stride * (height - 1) + the minimum stride */
int  AImageDecoder_decodeImage(AImageDecoder *d, void *pixels, size_t stride, size_t size);

int32_t AImageDecoderHeaderInfo_getWidth(const AImageDecoderHeaderInfo *info);
int32_t AImageDecoderHeaderInfo_getHeight(const AImageDecoderHeaderInfo *info);
const char *AImageDecoderHeaderInfo_getMimeType(const AImageDecoderHeaderInfo *info);
int32_t AImageDecoderHeaderInfo_getAndroidBitmapFormat(const AImageDecoderHeaderInfo *info);
int  AImageDecoderHeaderInfo_getAlphaFlags(const AImageDecoderHeaderInfo *info);
int32_t AImageDecoderHeaderInfo_getDataSpace(const AImageDecoderHeaderInfo *info);
#endif
