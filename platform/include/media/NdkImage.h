#ifndef _CAPK_MEDIA_NDKIMAGE_H
#define _CAPK_MEDIA_NDKIMAGE_H
/* AImage (libmediandk, API 24): one buffer from an AImageReader, such as a camera frame. A
   YUV_420_888 image has three planes, Y, U (Cb) and V (Cr), the chroma ones at half the width
   and height; each plane has its own row stride and pixel stride (in bytes), and the two
   chroma planes may share interleaved memory (pixel stride 2). A JPEG image has one plane:
   the file, its length the data length. Images are owned by their reader: AImage_delete each
   one before deleting the reader. */
#include <stdint.h>
#include <android/hardware_buffer.h>
#include <media/NdkMediaError.h>

typedef struct AImage AImage;
enum {
    AIMAGE_FORMAT_RGBA_8888 = 0x1, AIMAGE_FORMAT_RGBX_8888 = 0x2,
    AIMAGE_FORMAT_YUV_420_888 = 0x23, AIMAGE_FORMAT_PRIVATE = 0x22, AIMAGE_FORMAT_JPEG = 0x100
};
typedef struct AImageCropRect { int32_t left, top, right, bottom; } AImageCropRect;

void           AImage_delete(AImage *image);
media_status_t AImage_getWidth(const AImage *image, int32_t *width);
media_status_t AImage_getHeight(const AImage *image, int32_t *height);
media_status_t AImage_getFormat(const AImage *image, int32_t *format);
media_status_t AImage_getCropRect(const AImage *image, AImageCropRect *rect);
media_status_t AImage_getTimestamp(const AImage *image, int64_t *timestampNs);
media_status_t AImage_getNumberOfPlanes(const AImage *image, int32_t *numPlanes);
media_status_t AImage_getPlanePixelStride(const AImage *image, int planeIdx, int32_t *pixelStride);
media_status_t AImage_getPlaneRowStride(const AImage *image, int planeIdx, int32_t *rowStride);
media_status_t AImage_getPlaneData(const AImage *image, int planeIdx, uint8_t **data,
                                   int *dataLength);
/* API 26. The buffer is the image's, and goes with it. The fence of deleteAsync, a file that the
   image takes over, says when the GPU has read it; -1: it has. */
media_status_t AImage_getHardwareBuffer(const AImage *image, AHardwareBuffer **buffer);
void           AImage_deleteAsync(AImage *image, int releaseFenceFd);
#endif
