/* capk codec: what decode.c and video.c both do with Android's extractor and codec. */
#include "capk.h"
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <stdio.h>
#include <unistd.h>

AMediaExtractor *capk__codec_file(int fd, int64_t *size)
{
    *size = fd < 0 ? -1 : lseek(fd, 0, SEEK_END);
    AMediaExtractor *ex = *size > 0 ? AMediaExtractor_new() : NULL;
    if (ex && AMediaExtractor_setDataSourceFd(ex, fd, 0, *size) != AMEDIA_OK) { AMediaExtractor_delete(ex); ex = NULL; }
    if (fd >= 0) close(fd);
    return ex;
}

int capk__codec_feed(AMediaExtractor *ex, AMediaCodec *codec, int *fed)
{
    int given = 0;
    while (!*fed) {
        ssize_t i = AMediaCodec_dequeueInputBuffer(codec, 0);
        if (i < 0) break;
        size_t room = 0;
        uint8_t *buf = AMediaCodec_getInputBuffer(codec, (size_t)i, &room);
        ssize_t n = buf ? AMediaExtractor_readSampleData(ex, buf, room) : -1;
        int64_t t = n < 0 ? 0 : AMediaExtractor_getSampleTime(ex);
        *fed = n < 0;
        AMediaCodec_queueInputBuffer(codec, (size_t)i, 0, n < 0 ? 0 : (size_t)n, (uint64_t)(t < 0 ? 0 : t),
                                     *fed ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
        if (!*fed) AMediaExtractor_advance(ex);
        given = 1;
    }
    return given;
}
