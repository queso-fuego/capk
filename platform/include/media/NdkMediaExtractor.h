#ifndef _CAPK_MEDIA_NDKMEDIAEXTRACTOR_H
#define _CAPK_MEDIA_NDKMEDIAEXTRACTOR_H
/* AMediaExtractor (libmediandk, API 21): the tracks of a sound or video file, and their
   compressed samples in order. It reads the file itself, in another process: it may take a
   while, so use it off the main thread. */
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <media/NdkMediaError.h>
#include <media/NdkMediaFormat.h>

typedef struct AMediaExtractor AMediaExtractor;
typedef enum {
    AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC, AMEDIAEXTRACTOR_SEEK_NEXT_SYNC,
    AMEDIAEXTRACTOR_SEEK_CLOSEST_SYNC
} SeekMode;

AMediaExtractor *AMediaExtractor_new(void);
media_status_t AMediaExtractor_delete(AMediaExtractor *ex);
/* the fd can be closed as soon as this returns */
media_status_t AMediaExtractor_setDataSourceFd(AMediaExtractor *ex, int fd, off64_t offset, off64_t length);
size_t         AMediaExtractor_getTrackCount(AMediaExtractor *ex);
AMediaFormat  *AMediaExtractor_getTrackFormat(AMediaExtractor *ex, size_t idx);    /* to delete */
media_status_t AMediaExtractor_selectTrack(AMediaExtractor *ex, size_t idx);
/* the sample it is at: its bytes, copied (how many, or -1 after the last one), and its time in
   microseconds; advance goes to the next one, and returns false after the last */
ssize_t        AMediaExtractor_readSampleData(AMediaExtractor *ex, uint8_t *buffer, size_t capacity);
int64_t        AMediaExtractor_getSampleTime(AMediaExtractor *ex);
bool           AMediaExtractor_advance(AMediaExtractor *ex);
media_status_t AMediaExtractor_seekTo(AMediaExtractor *ex, int64_t seekPosUs, SeekMode mode);
#endif
