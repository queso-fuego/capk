#ifndef _CAPK_MEDIA_NDKMEDIACODEC_H
#define _CAPK_MEDIA_NDKMEDIACODEC_H
/* AMediaCodec (libmediandk, API 21): an encoder or decoder of the phone's. Buffers go round: an
   input buffer is asked for by its index, filled and queued; an output buffer comes with an
   index, is read and released. The calls here are the synchronous ones, for one thread. */
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <android/native_window.h>
#include <media/NdkMediaError.h>
#include <media/NdkMediaFormat.h>

typedef struct AMediaCodec AMediaCodec;
typedef struct AMediaCrypto AMediaCrypto;
typedef struct AMediaCodecBufferInfo {
    int32_t offset;
    int32_t size;
    int64_t presentationTimeUs;
    uint32_t flags;
} AMediaCodecBufferInfo;
enum {
    AMEDIACODEC_BUFFER_FLAG_KEY_FRAME = 1, AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG = 2,
    AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM = 4,
    AMEDIACODEC_CONFIGURE_FLAG_ENCODE = 1,
    /* what dequeueOutputBuffer returns besides an index */
    AMEDIACODEC_INFO_TRY_AGAIN_LATER = -1, AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED = -2,
    AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED = -3
};

AMediaCodec   *AMediaCodec_createDecoderByType(const char *mime_type);
AMediaCodec   *AMediaCodec_createEncoderByType(const char *mime_type);
media_status_t AMediaCodec_delete(AMediaCodec *codec);
media_status_t AMediaCodec_configure(AMediaCodec *codec, const AMediaFormat *format, ANativeWindow *surface,
                                     AMediaCrypto *crypto, uint32_t flags);
/* an encoder's window, whose pictures it encodes, after configure and before start; to release (API 26) */
media_status_t AMediaCodec_createInputSurface(AMediaCodec *codec, ANativeWindow **surface);
media_status_t AMediaCodec_signalEndOfInputStream(AMediaCodec *codec);          /* the last picture was sent (API 26) */
media_status_t AMediaCodec_start(AMediaCodec *codec);
media_status_t AMediaCodec_stop(AMediaCodec *codec);
media_status_t AMediaCodec_flush(AMediaCodec *codec);   /* forgets every buffer, queued or handed out */
uint8_t       *AMediaCodec_getInputBuffer(AMediaCodec *codec, size_t idx, size_t *out_size);
uint8_t       *AMediaCodec_getOutputBuffer(AMediaCodec *codec, size_t idx, size_t *out_size);
ssize_t        AMediaCodec_dequeueInputBuffer(AMediaCodec *codec, int64_t timeoutUs);
media_status_t AMediaCodec_queueInputBuffer(AMediaCodec *codec, size_t idx, off_t offset, size_t size,
                                            uint64_t time, uint32_t flags);
ssize_t        AMediaCodec_dequeueOutputBuffer(AMediaCodec *codec, AMediaCodecBufferInfo *info, int64_t timeoutUs);
media_status_t AMediaCodec_releaseOutputBuffer(AMediaCodec *codec, size_t idx, bool render);
/* onto the codec's surface, with this time instead of its own */
media_status_t AMediaCodec_releaseOutputBufferAtTime(AMediaCodec *codec, size_t idx, int64_t timestampNs);
AMediaFormat  *AMediaCodec_getOutputFormat(AMediaCodec *codec);          /* to delete */
#endif
