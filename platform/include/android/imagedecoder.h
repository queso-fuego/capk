#ifndef _CAPK_ANDROID_IMAGEDECODER_H
#define _CAPK_ANDROID_IMAGEDECODER_H
/* AImageDecoder (libjnigraphics, API 30; animation, API 31): PNG, JPEG, WebP, GIF, BMP, ICO,
   WBMP, HEIF and DNG into pixels. An animated GIF or WebP decodes frame by frame: each into
   the same buffer, untouched in between, since a frame may update only part of it; the
   decoder disposes of and blends frames itself. */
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

enum { ANDROID_IMAGE_DECODER_INFINITE = INT32_MAX };       /* getRepeatCount: forever */
enum {
    ANDROID_IMAGE_DECODER_DISPOSE_OP_NONE = 1, ANDROID_IMAGE_DECODER_DISPOSE_OP_BACKGROUND = 2,
    ANDROID_IMAGE_DECODER_DISPOSE_OP_PREVIOUS = 3
};
enum { ANDROID_IMAGE_DECODER_BLEND_OP_SRC = 1, ANDROID_IMAGE_DECODER_BLEND_OP_SRC_OVER = 2 };

typedef struct AImageDecoder AImageDecoder;
typedef struct AImageDecoderHeaderInfo AImageDecoderHeaderInfo;
typedef struct AImageDecoderFrameInfo AImageDecoderFrameInfo;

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

/* API 31. The setters above work only on the first frame: before advanceFrame, or after
   rewind (ANDROID_IMAGE_DECODER_INVALID_STATE otherwise). */
const char *AImageDecoder_resultToString(int result);
bool AImageDecoder_isAnimated(AImageDecoder *d);           /* more than one frame */
/* plays after the first: 0 plays once, ANDROID_IMAGE_DECODER_INFINITE loops */
int32_t AImageDecoder_getRepeatCount(AImageDecoder *d);
/* the next decodeImage decodes the next frame; ANDROID_IMAGE_DECODER_FINISHED after the last */
int  AImageDecoder_advanceFrame(AImageDecoder *d);
int  AImageDecoder_rewind(AImageDecoder *d);              /* back to the first frame */
int  AImageDecoder_getFrameInfo(AImageDecoder *d, AImageDecoderFrameInfo *info);
void AImageDecoder_setInternallyHandleDisposePrevious(AImageDecoder *d, bool handle);
AImageDecoderFrameInfo *AImageDecoderFrameInfo_create(void);
void AImageDecoderFrameInfo_delete(AImageDecoderFrameInfo *info);
int64_t AImageDecoderFrameInfo_getDuration(const AImageDecoderFrameInfo *info);   /* ns */
/* in the image's own pixels, whatever setTargetSize or setCrop asked for */
ARect AImageDecoderFrameInfo_getFrameRect(const AImageDecoderFrameInfo *info);
bool AImageDecoderFrameInfo_hasAlphaWithinBounds(const AImageDecoderFrameInfo *info);
int32_t AImageDecoderFrameInfo_getDisposeOp(const AImageDecoderFrameInfo *info);
int32_t AImageDecoderFrameInfo_getBlendOp(const AImageDecoderFrameInfo *info);
#endif
