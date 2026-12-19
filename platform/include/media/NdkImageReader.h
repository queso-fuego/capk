#ifndef _CAPK_MEDIA_NDKIMAGEREADER_H
#define _CAPK_MEDIA_NDKIMAGEREADER_H
/* AImageReader (libmediandk, API 24): a queue of images that a producer, such as the camera,
   draws into through the reader's ANativeWindow. The listener is called on a thread of the
   reader's own; AImageReader_delete waits for a running call to return, so do not call it
   holding a lock the listener takes. */
#include <stdint.h>
#include <android/native_window.h>
#include <media/NdkImage.h>

typedef struct AImageReader AImageReader;
typedef void (*AImageReader_ImageCallback)(void *context, AImageReader *reader);
typedef struct AImageReader_ImageListener {
    void *context;
    AImageReader_ImageCallback onImageAvailable;
} AImageReader_ImageListener;

/* maxImages: how many images the app may hold at once (acquireLatestImage needs 2) */
media_status_t AImageReader_new(int32_t width, int32_t height, int32_t format, int32_t maxImages,
                                AImageReader **reader);
/* usage: AHARDWAREBUFFER_USAGE_*; with those that only the GPU needs, format may be
   AIMAGE_FORMAT_PRIVATE: whatever the producer likes best (API 26) */
media_status_t AImageReader_newWithUsage(int32_t width, int32_t height, int32_t format, uint64_t usage,
                                         int32_t maxImages, AImageReader **reader);
void           AImageReader_delete(AImageReader *reader);
/* the window the producer draws into: the reader owns it (no ANativeWindow_release) */
media_status_t AImageReader_getWindow(AImageReader *reader, ANativeWindow **window);
media_status_t AImageReader_getWidth(const AImageReader *reader, int32_t *width);
media_status_t AImageReader_getHeight(const AImageReader *reader, int32_t *height);
media_status_t AImageReader_getFormat(const AImageReader *reader, int32_t *format);
media_status_t AImageReader_getMaxImages(const AImageReader *reader, int32_t *maxImages);
/* the newest image, dropping older ones; AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE if none */
media_status_t AImageReader_acquireLatestImage(AImageReader *reader, AImage **image);
media_status_t AImageReader_acquireNextImage(AImageReader *reader, AImage **image);
media_status_t AImageReader_setImageListener(AImageReader *reader,
                                             AImageReader_ImageListener *listener);
#endif
