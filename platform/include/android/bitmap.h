#ifndef _CAPK_ANDROID_BITMAP_H
#define _CAPK_ANDROID_BITMAP_H
/* The pixel formats and alpha flags AImageDecoder uses, reading a Java Bitmap's pixels, and
   compressing pixels. */
#include <jni.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum AndroidBitmapFormat {
    ANDROID_BITMAP_FORMAT_NONE = 0, ANDROID_BITMAP_FORMAT_RGBA_8888 = 1,
    ANDROID_BITMAP_FORMAT_RGB_565 = 4, ANDROID_BITMAP_FORMAT_RGBA_4444 = 7,
    ANDROID_BITMAP_FORMAT_A_8 = 8, ANDROID_BITMAP_FORMAT_RGBA_F16 = 9,
    ANDROID_BITMAP_FORMAT_RGBA_1010102 = 10
};
enum {
    ANDROID_BITMAP_FLAGS_ALPHA_PREMUL = 0, ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE = 1,
    ANDROID_BITMAP_FLAGS_ALPHA_UNPREMUL = 2, ANDROID_BITMAP_FLAGS_ALPHA_MASK = 0x3,
    ANDROID_BITMAP_FLAGS_ALPHA_SHIFT = 0
};
typedef struct {
    uint32_t width, height, stride;     /* stride in bytes */
    int32_t format;
    uint32_t flags;
} AndroidBitmapInfo;
/* 0, or negative on an error. The pixels stay where they are from lock to unlock. */
int AndroidBitmap_getInfo(JNIEnv *env, jobject bitmap, AndroidBitmapInfo *info);
int AndroidBitmap_lockPixels(JNIEnv *env, jobject bitmap, void **pixels);
int AndroidBitmap_unlockPixels(JNIEnv *env, jobject bitmap);
enum AndroidBitmapCompressFormat {
    ANDROID_BITMAP_COMPRESS_FORMAT_JPEG = 0, ANDROID_BITMAP_COMPRESS_FORMAT_PNG = 1,
    ANDROID_BITMAP_COMPRESS_FORMAT_WEBP_LOSSY = 3, ANDROID_BITMAP_COMPRESS_FORMAT_WEBP_LOSSLESS = 4
};
/* fn gets the file piece by piece, and returns false to stop. dataspace: an ADataSpace */
typedef bool (*AndroidBitmap_CompressWriteFunc)(void *user, const void *data, size_t size);
int AndroidBitmap_compress(const AndroidBitmapInfo *info, int32_t dataspace, const void *pixels, int32_t format,
                           int32_t quality, void *user, AndroidBitmap_CompressWriteFunc fn);
#endif
