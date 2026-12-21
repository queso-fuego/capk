#ifndef _CAPK_AAUDIO_AAUDIO_H
#define _CAPK_AAUDIO_AAUDIO_H
/* AAudio (libaaudio.so, API 26): low-latency audio streams. Values as in the NDK's AAudio.h. */
#include <stdint.h>
#include <time.h>
typedef int32_t aaudio_result_t;
typedef int32_t aaudio_direction_t;
typedef int32_t aaudio_format_t;
typedef int32_t aaudio_sharing_mode_t;
typedef int32_t aaudio_performance_mode_t;
typedef int32_t aaudio_stream_state_t;
typedef int32_t aaudio_usage_t;
typedef int32_t aaudio_content_type_t;
typedef int32_t aaudio_input_preset_t;
typedef int32_t aaudio_data_callback_result_t;
typedef struct AAudioStreamStruct AAudioStream;
typedef struct AAudioStreamBuilderStruct AAudioStreamBuilder;

enum { AAUDIO_UNSPECIFIED = 0 };
enum { AAUDIO_DIRECTION_OUTPUT = 0, AAUDIO_DIRECTION_INPUT = 1 };
enum { AAUDIO_FORMAT_INVALID = -1, AAUDIO_FORMAT_UNSPECIFIED = 0, AAUDIO_FORMAT_PCM_I16 = 1,
       AAUDIO_FORMAT_PCM_FLOAT = 2 };
enum { AAUDIO_OK = 0, AAUDIO_ERROR_BASE = -900, AAUDIO_ERROR_DISCONNECTED = -899,
       AAUDIO_ERROR_ILLEGAL_ARGUMENT = -898, AAUDIO_ERROR_INTERNAL = -896,
       AAUDIO_ERROR_INVALID_STATE = -895, AAUDIO_ERROR_INVALID_HANDLE = -892,
       AAUDIO_ERROR_UNIMPLEMENTED = -890, AAUDIO_ERROR_UNAVAILABLE = -889,
       AAUDIO_ERROR_NO_FREE_HANDLES = -888, AAUDIO_ERROR_NO_MEMORY = -887,
       AAUDIO_ERROR_NULL = -886, AAUDIO_ERROR_TIMEOUT = -885, AAUDIO_ERROR_WOULD_BLOCK = -884,
       AAUDIO_ERROR_INVALID_FORMAT = -883, AAUDIO_ERROR_OUT_OF_RANGE = -882,
       AAUDIO_ERROR_NO_SERVICE = -881, AAUDIO_ERROR_INVALID_RATE = -880 };
enum { AAUDIO_STREAM_STATE_UNINITIALIZED = 0, AAUDIO_STREAM_STATE_UNKNOWN = 1,
       AAUDIO_STREAM_STATE_OPEN = 2, AAUDIO_STREAM_STATE_STARTING = 3,
       AAUDIO_STREAM_STATE_STARTED = 4, AAUDIO_STREAM_STATE_PAUSING = 5,
       AAUDIO_STREAM_STATE_PAUSED = 6, AAUDIO_STREAM_STATE_FLUSHING = 7,
       AAUDIO_STREAM_STATE_FLUSHED = 8, AAUDIO_STREAM_STATE_STOPPING = 9,
       AAUDIO_STREAM_STATE_STOPPED = 10, AAUDIO_STREAM_STATE_CLOSING = 11,
       AAUDIO_STREAM_STATE_CLOSED = 12, AAUDIO_STREAM_STATE_DISCONNECTED = 13 };
enum { AAUDIO_SHARING_MODE_EXCLUSIVE = 0, AAUDIO_SHARING_MODE_SHARED = 1 };
enum { AAUDIO_PERFORMANCE_MODE_NONE = 10, AAUDIO_PERFORMANCE_MODE_POWER_SAVING = 11,
       AAUDIO_PERFORMANCE_MODE_LOW_LATENCY = 12 };
enum { AAUDIO_USAGE_MEDIA = 1, AAUDIO_USAGE_ASSISTANCE_SONIFICATION = 13, AAUDIO_USAGE_GAME = 14 };
enum { AAUDIO_CONTENT_TYPE_SPEECH = 1, AAUDIO_CONTENT_TYPE_MUSIC = 2,
       AAUDIO_CONTENT_TYPE_MOVIE = 3, AAUDIO_CONTENT_TYPE_SONIFICATION = 4 };
/* what an input stream is for, which picks the device's processing (gain, noise suppression) */
enum { AAUDIO_INPUT_PRESET_GENERIC = 1, AAUDIO_INPUT_PRESET_CAMCORDER = 5,
       AAUDIO_INPUT_PRESET_VOICE_RECOGNITION = 6, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION = 7,
       AAUDIO_INPUT_PRESET_UNPROCESSED = 9, AAUDIO_INPUT_PRESET_VOICE_PERFORMANCE = 10 };
enum { AAUDIO_CALLBACK_RESULT_CONTINUE = 0, AAUDIO_CALLBACK_RESULT_STOP = 1 };

/* Both callbacks run on a thread AAudio owns, not the app's main thread. */
typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(AAudioStream *stream,
    void *userData, void *audioData, int32_t numFrames);
typedef void (*AAudioStream_errorCallback)(AAudioStream *stream, void *userData,
                                           aaudio_result_t error);

const char *AAudio_convertResultToText(aaudio_result_t r);
const char *AAudio_convertStreamStateToText(aaudio_stream_state_t s);
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **builder);

void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, aaudio_direction_t d);
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t rate);
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t channels);
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, aaudio_format_t f);
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, aaudio_sharing_mode_t m);
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, aaudio_performance_mode_t m);
void AAudioStreamBuilder_setBufferCapacityInFrames(AAudioStreamBuilder *b, int32_t frames);
/* API 28 */
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, aaudio_usage_t u);
/* API 28 */
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, aaudio_content_type_t t);
/* API 28 */
void AAudioStreamBuilder_setInputPreset(AAudioStreamBuilder *b, aaudio_input_preset_t p);
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb,
                                         void *userData);
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb,
                                          void *userData);
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **stream);
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b);

aaudio_result_t AAudioStream_close(AAudioStream *s);
aaudio_result_t AAudioStream_requestStart(AAudioStream *s);
aaudio_result_t AAudioStream_requestPause(AAudioStream *s);
aaudio_result_t AAudioStream_requestFlush(AAudioStream *s);
aaudio_result_t AAudioStream_requestStop(AAudioStream *s);
aaudio_stream_state_t AAudioStream_getState(AAudioStream *s);
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *s, aaudio_stream_state_t from,
                                                aaudio_stream_state_t *to, int64_t timeoutNanos);
aaudio_result_t AAudioStream_write(AAudioStream *s, const void *buf, int32_t frames,
                                   int64_t timeoutNanos);
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *s, int32_t frames);
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s);
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s);
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s);
int64_t AAudioStream_getFramesWritten(AAudioStream *s);
int64_t        AAudioStream_getFramesRead(AAudioStream *s);     /* by the app, of an input stream, since it opened */
aaudio_result_t AAudioStream_getTimestamp(AAudioStream *s, clockid_t clock, int64_t *frame, int64_t *ns);
int32_t AAudioStream_getXRunCount(AAudioStream *s);
int32_t AAudioStream_getSampleRate(AAudioStream *s);
int32_t AAudioStream_getChannelCount(AAudioStream *s);
aaudio_format_t AAudioStream_getFormat(AAudioStream *s);
aaudio_sharing_mode_t AAudioStream_getSharingMode(AAudioStream *s);
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *s);
#endif
